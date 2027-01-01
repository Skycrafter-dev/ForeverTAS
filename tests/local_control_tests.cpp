#include "conditions/condition_program.h"
#include "searches/release_search_features.h"
// The same tab model, controllers and compiled command palette as the app.
// No user session, pack, GPU, network, model or microphone required.
// Run with --benchmark for distributions, not machine-specific pass/fail gates.
#include "app/app_settings.h"
#include "app/app_preferences.h"
#include "app/dock_layout.h"
#include "app/local_control.h"
#include "app/voice_modules.h"
#include "app/script_bank.h"
#include "app/local_option_discovery.h"
#include "app/setup_library.h"
#include "app/unit_display.h"
#include "viewer/whiteboard_model.h"
#include "app/local_pass_window.h"
#include "app/local_current_result.h"
#include "app/local_result_discovery.h"
#include "app/search_session_store.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "app/guided_run.h"
#include "app/voice_feedback_log.h"
#include <QUuid>
#include "app/edit_history.h"
#include "searches/algorithm_registry.h"
#ifdef FOREVERTAS_LOCAL_VOICE
#include "app/local_voice.h"
#include "diagnostics/diagnostics_log.h"
#include "app/local_moonshine.h"
#include "app/voice_model_installer.h"
#include <QNetworkProxy>
#include "app/local_registry_edits.h"
#include "viewer/jump_history.h"
#endif
#include "app/mcp_bridge.h"
#include "app/mcp_protocol.h"
#include "app/remote/remote_search.h"
#include "test_tabs.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QTemporaryDir>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QTimer>
#include <QJSValue>
#include <QQuickItem>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStringListModel>
#include <QScopeGuard>
#include <QTest>
#include <QImage>
#include <QColor>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace forevertas::app;

// Built into forevertas_gui / forevertas_voice_host in every configuration.
#include "app/voice_understanding.h"
#include "app/local_voice_decision.h"
#include "app/local_voice_codec.h"
#include "app/local_program.h"
#include "app/local_search_plan.h"
#include "app/action_surface.h"
#include "app/voice_answer_check.h"
#ifdef FOREVERTAS_LOCAL_VOICE
#include "app/local_account_home.h"
// Test binary's account-home dependency; never linked into the product. A
// dummy source can archive in a temporary RC while HOME itself stays isolated.
namespace forevertas::app {
QString VoiceCaptureAccountHome(){
    const auto synthetic=qEnvironmentVariable("FOREVERTAS_SYNTHETIC_ACCOUNT_HOME");
    if(!synthetic.isEmpty() && qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy" &&
       qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen")return synthetic;
    return SystemVoiceAccountHome();
}
}
#endif
namespace {

using Fixture = forevertas::tests::TestTabs;
int checks = 0;

void Check(bool ok, const char *why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}

QString Status(const QVariantMap &response) { return response.value(QStringLiteral("status")).toString(); }
QString Ticket(const QVariantMap &response) { return response.value(QStringLiteral("ticket")).toString(); }

QVariantMap Send(LocalControl &control, const QString &text) {
    return control.submit(control.begin(), text);
}

// A comma between digits stays part of one number: "at 2,5 seconds" is not
// from 2 to 5 seconds.
void CheckDecimalCommas() {
    const auto same = [](const char *comma, const char *point) {
        QString problem;
        const auto a = ParseLocalIntent(QString::fromLatin1(comma), problem);
        const auto b = ParseLocalIntent(QString::fromLatin1(point), problem);
        Check(a && b && a->action == b->action && a->integer == b->integer && a->argument == b->argument, comma);
    };
    same("delete the inputs at 2,5 seconds", "delete the inputs at 2.5 seconds");
    same("delete all inputs after 12,25 seconds", "delete all inputs after 12.25 seconds");
    same("delete inputs between 2,5 and 6,25 seconds", "delete inputs between 2.5 and 6.25 seconds");
    same("shift inputs after 2,5 seconds by 0,250 seconds", "shift inputs after 2.5 seconds by 0.25 seconds");
    for (const auto *unclear : {"show the inputs at 2,5 seconds", "delete all inputs after 12,500 seconds",
                                "delete the inputs at 2,5"}) {
        QString problem;
        Check(!ParseLocalIntent(QString::fromLatin1(unclear), problem), unclear);
    }
}

void CheckGuideInstallPaths() {
    const auto create=[](const QString &filePath) {
        const QFileInfo file(filePath);
        Check(QDir().mkpath(file.absolutePath()),"could not create fixture directory");
        QFile fixture(filePath);
        Check(fixture.open(QIODevice::WriteOnly) && fixture.write("path fixture")==12,
              "could not create guide path fixture");
    };
    QTemporaryDir root;
    Check(root.isValid(),"could not create temporary guide layout");
    const auto location=[&](const QString &name){return root.filePath(name);};
    const auto regular=location("standard/GameData/Tracks/Campaigns/Nations/White/A12-Speed.Replay.gbx");
    create(regular);
    Check(QDir().mkpath(location("standard/Packs")) &&
          InstalledA12GuideReplay(location("standard/Packs"))==regular,"standard guide installation");
    const auto mixed=location("mixed/gamedata/tracks/Campaigns/nations/WHITE/a12-speed.Replay.GBX");
    create(mixed);
    Check(QDir().mkpath(location("mixed/Packs")) &&
          InstalledA12GuideReplay(location("mixed/Packs"))==mixed,"case-sensitive guide installation");
    const auto local=location("nested/GameData/Tracks/Campaigns/Nations/Blanc/A12-Speed.Replay.Gbx");
    create(local);
    Check(QDir().mkpath(location("nested/GameData/Packs")) &&
          InstalledA12GuideReplay(location("nested/GameData/Packs"))==local,"nested packs with a localized tier");
    create(location("nested/GameData/Tracks/Campaigns/Nations/Weiss/A12-Speed.Replay.Gbx"));
    Check(InstalledA12GuideReplay(location("nested/GameData/Packs")).isEmpty(),
          "ambiguous installed guide should not choose an arbitrary file");
    create(location("root/A12-Speed.Replay.gbx"));
    Check(QDir().mkpath(location("root/Packs")) &&
          InstalledA12GuideReplay(location("root/Packs")).isEmpty() &&
          InstalledA12GuideReplay(QString()).isEmpty(),
          "guide search escaped its expected game layout");
}

void TestPassWindowLanguage() {
    struct Case { const char *text; int start; ReplayEventKind end; int number; int offset; };
    for (const auto &test : {
        Case{"Make the input modifications from 0.5s to the checkpoint pick-up time.", 500, ReplayEventKind::Only, 0, 0},
        Case{"Set input modification window from half a second until the next checkpoint", 500, ReplayEventKind::Next, 0, 0},
        Case{"Set enabled pass windows from five hundred milliseconds to checkpoint one", 500, ReplayEventKind::Number, 1, 0},
        Case{"Limit mutations from the start until the first checkpoint", 0, ReplayEventKind::First, 0, 0},
        Case{"Keep the mutation window from ten ticks until just before the last checkpoint", 100, ReplayEventKind::Last, 0, -10},
        Case{"Set pass windows from .5 seconds through the finish", 500, ReplayEventKind::Finish, 0, 0},
        Case{"Set enabled pass windows from zero point five seconds to the next checkpoint", 500, ReplayEventKind::Next, 0, 0},
        Case{"Change the pass window from five seconds to when the car picks up the checkpoint", 5000, ReplayEventKind::Only, 0, 0},
        Case{"Set the input modification window from half a second until it picks up the checkpoint", 500, ReplayEventKind::Only, 0, 0},
        Case{"Please set all enabled pass windows from 30 milliseconds to checkpoint 13", 30, ReplayEventKind::Number, 13, 0},
    }) {
        QString problem;
        const auto text = QString::fromUtf8(test.text);
        const auto intent = ParseLocalIntent(text, problem);
        Check(intent && intent->action == LocalAction::PassWindow && intent->passWindow &&
              !intent->passWindow->capability && !intent->passWindow->startEvent &&
              intent->passWindow->startMs == test.start && intent->passWindow->endEvent &&
              intent->passWindow->endEvent->kind == test.end &&
              intent->passWindow->endEvent->number == test.number && intent->passWindow->endEvent->offsetMs == test.offset,
              "native English window duration or contextual reference has changed");
        Check(NeedsIndependentShortVoice(*intent) && ConfirmShortVoiceIntent(*intent, text),
              "pass edit doesn't require exact independent complete speech");
    }
    const auto exact = QStringLiteral("set enabled pass windows from half a second until the next checkpoint");
    QString problem;
    const auto base = ParseLocalIntent(exact, problem);
    Check(base && ConfirmShortVoiceIntent(*base, "set pass windows from 500 ms to the next checkpoint"),
          "equivalent independent unit words should agree");
    for (const auto *bad : {"set pass windows from 5 ms to checkpoint time",
                             "set pass windows from 0,005s to checkpoint time",
                             "set pass windows from -0.5 seconds to checkpoint time",
                             "set pass windows from 500 to checkpoint time",
                             "set pass windows from two minutes to checkpoint time",
                             "set pass windows from 1.5 ticks to checkpoint time",
                             "set pass windows from half a second until checkpoint time, then start",
                             "set pass windows from half a second until checkpoint time no wait",
                             "set pass windows from half a second until checkpoint time except the first pass",
                             "set pass windows for tab two from half a second until the next checkpoint",
                             "set pass windows from half a second until either checkpoint",
                             "do not set pass windows from half a second until the next checkpoint"}) {
        const auto text = QString::fromUtf8(bad);
        Check(!ParseLocalIntent(text, problem) && !ConfirmShortVoiceIntent(*base, text),
              "invalid scope/quantity/unit/tail became an actionable edit");
    }
    for (const auto *other : {"set pass windows from five seconds to the next checkpoint",
                               "set pass windows from 500 ms to the previous checkpoint",
                               "set pass windows from 500 ms to checkpoint one",
                               "set pass windows from 500 ms to just before the next checkpoint"})
        Check(!ConfirmShortVoiceIntent(*base, QString::fromUtf8(other)),
              "speech witness accepted a different quantity or scope");
}

void TestScopedPassWindowLanguage() {
    using namespace forevertas;
    const auto exact = QStringLiteral("For steering-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint");
    QString problem;
    const auto chosen = ParseLocalIntent(exact, problem);
    Check(chosen && chosen->passWindow && chosen->passWindow->capability &&
          chosen->passWindow->capability->channel == ModifierChannel::Steering &&
          chosen->passWindow->capability->access == ModifierAccess::Writes &&
          chosen->passWindow->preserveFirstMatch && chosen->passWindow->startEvent &&
          chosen->passWindow->startEvent->kind == ReplayEventKind::Next &&
          chosen->passWindow->startEvent->offsetMs == -500 && chosen->passWindow->endAtStartEvent &&
          !chosen->passWindow->endEvent, "scoped window did not bind all independent intent fields");
    const auto actual = chosen->passWindow->subset();
    Check(actual.exclude.size() == 1 && actual.exclude.front().domain == LocalPassOrdinalDomain::CapabilityOrder &&
          actual.exclude.front().first == 1 && actual.exclude.front().last == 1, "wrong exclusion domain");
    Check(ConfirmShortVoiceIntent(*chosen, "for passes that write steering inputs except the first matching pass set the window from five hundred milliseconds before the next checkpoint until that checkpoint"),
          "equivalent phrases didn't resolve the same scope/range");
    for (const auto *changed : {
        "for steering reading passes except the first matching one set the window from half a second before the next checkpoint to the checkpoint",
        "for steering writing passes set the window from half a second before the next checkpoint to the checkpoint",
        "for steering writing passes except the first matching one set the window from five seconds before the next checkpoint to the checkpoint",
        "for brake writing passes except the first matching one set the window from half a second before the next checkpoint to the checkpoint",
        "for steering writing passes except the first matching one set the window from half a second before the next checkpoint to the last checkpoint"
    }) {
        Check(ParseLocalIntent(QString::fromUtf8(changed), problem).has_value() &&
              !ConfirmShortVoiceIntent(*chosen, QString::fromUtf8(changed)), "independent witness allowed different scope/reference");
    }
    for (const auto *malformed : {
        "for steering writing passes except the first one set the window from half a second before the next checkpoint to the checkpoint",
        "for steering writing passes set the window from half a second before the next checkpoint to the checkpoint no cancel",
        "for steering writing passes set the window from half a second before the next checkpoint to the checkpoint and start the search",
        "for all enabled passes set the window from half a second to that checkpoint",
        "for steering writer or gas writer passes set the window from half a second to the checkpoint"
    }) {
        Check(!ParseLocalIntent(QString::fromUtf8(malformed), problem) &&
              !ConfirmShortVoiceIntent(*chosen, QString::fromUtf8(malformed)), "qualified unsafe scope became a broader mutation");
    }
    ReplayEventSnapshot run{{QStringLiteral("selected"), 2, 1}, 4500, 10000, 10, {{1,3200,false},{1,8700,false}}};
    const auto band = BindLocalPassWindowRange(*chosen->passWindow, run);
    Check(band.status == LocalPassWindowStatus::Ready && band.from == 8200 && band.to == 8700 &&
          band.startBound && band.startBound->selectedOrdinal == 2, "same-event end picked another occurrence");
    run.currentMs = 9000;
    const auto still = BindLocalPassWindowRange(*chosen->passWindow, run, &band);
    Check(still.status == LocalPassWindowStatus::Ready && still.from == 8200 && still.to == 8700,
          "playhead drift redirected a pinned event-relative range");
    auto ambiguous = *chosen->passWindow;
    ambiguous.startEvent->kind = ReplayEventKind::Only;
    Check(BindLocalPassWindowRange(ambiguous, run).status == LocalPassWindowStatus::Ambiguous,
          "repeated pickup was guessed for an incomplete scope");
    run.splits.back().timeMs = 8710;
    Check(BindLocalPassWindowRange(*chosen->passWindow, run, &band).status == LocalPassWindowStatus::Stale,
          "changed pickup was treated as the same frozen range");
}

void TestWindowSequenceLanguage() {
    QString problem;
    const auto a = ParseLocalIntent("Set pass windows from half a second until the first checkpoint, then go to the window end", problem);
    const auto b = ParseLocalIntent("For passes that modify steering inputs, set the window from just before the first checkpoint to that checkpoint. After that, move the playhead to the window start.", problem);
    const auto c = ParseLocalIntent("For steering-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint, then jump there.", problem);
    Check(a && a->passWindow && a->passWindow->navigation==LocalWindowNavigation::End &&
          !a->passWindow->capability && a->passWindow->startMs==500, "ordinary dependent end not parsed");
    Check(b && b->passWindow && b->passWindow->navigation==LocalWindowNavigation::Start && b->passWindow->capability &&
          b->passWindow->startEvent && b->passWindow->startEvent->offsetMs==-10 && b->passWindow->endAtStartEvent,
          "scoped dependent start lost its specific same-checkpoint reference");
    Check(c && c->passWindow && c->passWindow->preserveFirstMatch &&
          c->passWindow->navigation==LocalWindowNavigation::End, "dependent 'there' escaped its exact bound");
    Check(NeedsIndependentShortVoice(*a) &&
          ConfirmShortVoiceIntent(*a,"set pass windows from five hundred milliseconds until the first checkpoint then go there") &&
          ConfirmShortVoiceIntent(*a,"set pass windows from 500ms until the first checkpoint then go to that checkpoint"),
          "equivalent dependent end witnesses refused");
    for (const auto *other : {
        "set pass windows from 500ms until the first checkpoint",
        "set pass windows from 500ms until the first checkpoint then go to the window start",
        "set pass windows from 500ms until the first checkpoint then go to the window end no wait",
        "set pass windows from 500ms until the first checkpoint then go to the window end and start search",
        "set pass windows from 500ms until the first checkpoint then go to 3 seconds"
    }) Check(!ConfirmShortVoiceIntent(*a,QString::fromUtf8(other)),"partial or conflicting follow-up passed independent speech");
    Check(!ParseLocalIntent("set pass windows from 500ms until just before the first checkpoint then go to that checkpoint",problem) &&
          !ParseLocalIntent("set pass windows from 500ms until the first checkpoint then go to the window end then stop search",problem),
          "offset anchor or a third action was inferred");
}

void TestFirstRunLanguage() {
    QString reason;
    const auto exact=ParseLocalIntent("Open the guided first run.",reason);
    Check(exact && exact->action==LocalAction::OpenFirstRun && LocalActionEffect(exact->action)==LocalEffect::Create &&
          NeedsIndependentShortVoice(*exact) && ConfirmShortVoiceIntent(*exact,"show me the guided A twelve run"),
          "built-in guide is not one independently confirmed named action");
    for (const auto *phrase : {"start the guided first run", "show me the guided A12 run",
                               "show me the guided first run", "open guided first run"}) {
        const auto candidate=ParseLocalIntent(QString::fromLatin1(phrase),reason);
        Check(candidate && candidate->action==LocalAction::OpenFirstRun &&
              ConfirmShortVoiceIntent(*exact,QString::fromLatin1(phrase)),
              "equivalent named guide was not recognized");
    }
    for (const auto *phrase : {"open the first run", "open A12", "show me the guided A thirteen run",
                               "open the guided second run", "open the guided first run no wait",
                               "open the guided first run and start search", "open /tmp/A12-Speed.Replay.Gbx",
                               "open the guided first run in this tab", "resume the current search"}) {
        const auto candidate=ParseLocalIntent(QString::fromLatin1(phrase),reason);
        Check((!candidate || candidate->action!=LocalAction::OpenFirstRun) &&
               !ConfirmShortVoiceIntent(*exact,QString::fromLatin1(phrase)),
              "guide became an arbitrary replay, replacement, cancellation or compound");
    }
}

void TestContextualSpeechWitness() {
    QString reason;
    const auto pair=QStringLiteral("seek to checkpoint one and then play from there");
    const auto bridge=QStringLiteral("seek to checkpoint one end then play from there");
    const auto typed=ParseLocalIntent(bridge,reason);
    Check(!typed || typed->replayFollowup==LocalReplayFollowup::None,
          "acoustic order alternative leaked into typed command grammar");
    Check(ReconcileSpokenReplayOrder(bridge,pair).value_or(QString())==pair,
          "exact two-reader agreement did not repair the closed spoken connector");
    for (const auto *other:{
        "seek to checkpoint one end then play from there",
        "seek to checkpoint two and then play from there",
        "seek to checkpoint one", "seek to checkpoint one and then pause",
        "seek to checkpoint one or two and then play from there",
        "seek to checkpoint one and then play from there no stop"}) {
        Check(!ReconcileSpokenReplayOrder(bridge,QString::fromLatin1(other)),
              "connector repair overrode timing, an alternative, or a changed continuation");
    }
    Check(!ReconcileSpokenReplayOrder("go to the end then play",pair) &&
          !ReconcileSpokenReplayOrder("seek to checkpoint one end then play then go",pair),
          "a literal replay end or an extra action was rewritten as a connector");

    const auto copy=ParseLocalIntent("open the selected saved result in a new tab then move to its checkpoint one",reason);
    Check(copy && copy->openedReplaySeek &&
          ConfirmShortVoiceIntent(*copy,"open the selected saved result in a new tab then moved to it's checkpoint one"),
          "an isolated copy-navigation verb spelling lost the exact dependent reference");
    for (const auto *other:{
        "open the current best result in a new tab then moved to it's checkpoint one",
        "open the selected saved result in a new tab then moved to it's checkpoint two",
        "open the selected saved result in a new tab then moved to checkpoint one in the original tab",
        "open the selected saved result in a new tab then moved to it's checkpoint one then keep it"}) {
        Check(!ConfirmShortVoiceIntent(*copy,QString::fromLatin1(other)),
              "copy witness repair ignored its source, ordinal, scope or extra action");
    }

    const auto scoped=QStringLiteral("for passes that write steering inputs except the first matching one set the window from half a second before the first checkpoint to that checkpoint then jump to its start");
    const auto write=ParseLocalIntent(scoped,reason);
    const auto acoustic=QString(scoped).replace("that write steering","that right steering").replace("its start","it's start");
    Check(write && write->passWindow && ConfirmShortVoiceIntent(*write,acoustic),
          "a verb-slot write homophone and a possessive lost the same typed scope and range");
    for (const auto &different:{
        QString(acoustic).replace("right steering","read steering"),
        QString(acoustic).replace("right steering","read right steering"),
        QString(acoustic).replace("right steering","right brake"),
        QString(acoustic).replace("first matching","first enabled"),
        QString(acoustic).replace("half a second","five seconds"),
        QString(acoustic).replace("it's start","it's end"),
        acoustic + " then start the search", acoustic + " no wait"}) {
        Check(!ConfirmShortVoiceIntent(*write,different),
              "writer witness repair ignored an explicit direction, channel, quantity, selection or tail");
    }

    const auto compare=ParseLocalIntent("how much behind is the selected history preview at its first pick up versus a loaded comparison car",reason);
    const auto heard=QStringLiteral("how much behind his the selected history preview at it's first pick up versus a loaded comparison car");
    Check(compare && compare->action==LocalAction::CompareFirstPickup &&
          compare->pickupReference==LocalPickupReference::LoadedComparisonCar &&
          ConfirmShortVoiceIntent(*compare,heard), "comparison function-word pronunciation lost explicit native roles");
    for (const auto &other:{
        QString(heard).replace("selected history preview","previous history result"),
        QString(heard).replace("selected history preview","selected history previous"),
        QString(heard).replace("first pick up","second pick up"),
        QString(heard).replace("a loaded comparison car","the base run"),
        QString(heard).replace("a loaded comparison car","the current run"),
        QString(heard).replace("how much behind","how many behind"),
        heard + " forget it"}) {
        Check(!ConfirmShortVoiceIntent(*compare,other),
              "comparison repair inferred an unsupported role, pickup, kind of question, or aborted action");
    }
}

void TestOrderedSpeechEvidence() {
    QString reason;
    for (const auto &pair : {std::pair{"one","won"}, {"two","to"}, {"two","too"},
                             {"four","for"}, {"four","fore"}, {"eight","ate"}}) {
        const auto text=QStringLiteral("seek to checkpoint %1 then play from there").arg(pair.first);
        const auto heard=QStringLiteral("seek to check point %1 than play from there").arg(pair.second);
        const auto original=ParseLocalIntent(text,reason);
        const auto typedNoise=ParseLocalIntent(heard,reason);
        Check(original && original->replayEvent && original->replayEvent->kind==ReplayEventKind::Number &&
              original->replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent &&
              (!typedNoise || typedNoise->replayFollowup==LocalReplayFollowup::None) &&
              ConfirmShortVoiceIntent(*original,heard),
              "a closed replay-number sound was lost, or was made a typed command");
        for (const auto &other:{heard+" no stop",heard+" then go to the last checkpoint",
                QString(heard).replace("from there","from a different one"),
                QString(heard).replace("play from there","start the search"),
                QString(heard).replace("than play","or three then play"),
                QString(heard).replace("seek to","go to just before"),
                QString(heard).replace("than play","then\nplay")})
            Check(!ConfirmShortVoiceIntent(*original,other),
                  "an alternate number, time, action or aborted pair reached the selected effect");
    }
    for (const auto &word:{std::pair{"second",2},{"third",3},{"fourth",4}}) {
        const auto order=QStringLiteral("the %1 checkpoint").arg(QLatin1String(word.first));
        const auto text=QStringLiteral("seek to just before %1 then play from there").arg(order);
        const auto intent=ParseLocalIntent(text,reason);
        const auto displayed=QStringLiteral("checkpoint number %1").arg(word.second);
        Check(intent && intent->replayEvent==ReplayEventReference{ReplayEventKind::Ordinal,word.second,-10} &&
              ConfirmShortVoiceIntent(*intent,QString(text).replace("checkpoint","check point")) &&
              !ConfirmShortVoiceIntent(*intent,QString(text).replace(order,displayed)) &&
              !ConfirmShortVoiceIntent(*intent,QString(text).replace("just before","just after")),
              "ordinal playback lost the pickup, offset, or distinction from a displayed ID");
        const auto newTab=QStringLiteral("open the selected history result in a new tab then go to its %1 checkpoint")
                                .arg(QLatin1String(word.first));
        const auto copy=ParseLocalIntent(newTab,reason);
        Check(copy && copy->openedReplaySeek==ReplayEventReference{ReplayEventKind::Ordinal,word.second,0} &&
              !ConfirmShortVoiceIntent(*copy,QString(newTab).replace(QStringLiteral("%1 checkpoint").arg(QLatin1String(word.first)),displayed)),
              "an ordered History destination was confused with the displayed CP index");
        const auto window=ParseLocalIntent(QStringLiteral("set pass windows from just before %1 to that checkpoint then go to its end").arg(order),reason);
        Check(window && window->passWindow && window->passWindow->endAtStartEvent &&
              window->passWindow->startEvent==intent->replayEvent,
              "dependent window did not retain the exact same occurrence");
    }
    const auto direct=ParseLocalIntent("go to checkpoint two",reason);
    Check(direct && !ConfirmShortVoiceIntent(*direct,"go to checkpoint to"),
          "an ambiguous trailing preposition was interpreted as a standalone number");
    const auto pair=QStringLiteral("move to checkpoint number three then resume from that point");
    const auto plural=QStringLiteral("move to checkpoint numbers three then resume from that point");
    const auto free=QStringLiteral("move to check point number three then resume from that point");
    Check(CorroborateReplayPlayback(plural,pair,free),
          "an explicitly numbered seek with a split independent reading was not corroborated");
    for (const auto &conflict:{
            QStringLiteral("move to the first checkpoint then resume from that point"),
            QStringLiteral("move to checkpoint number three"),
            QStringLiteral("move to checkpoint number three then pause"),
            QStringLiteral("move to checkpoint number three then start the search"),
            QStringLiteral("move to checkpoint three or four then resume from that point"),
            QStringLiteral("move to checkpoint number three then resume from a different one"),
            QString(plural).replace("three","four"),pair+" no wait",pair+" then stop"})
        Check(!CorroborateReplayPlayback(conflict,pair,free) &&
              !CorroborateReplayPlayback(plural,pair,conflict) &&
              !CorroborateReplayPlayback(plural,conflict,free),
              "a competing reading was discarded in favor of a replay pair");
    const auto single=QStringLiteral("seek to checkpoint one then play from there");
    const auto noise=QStringLiteral("seek to checkpoint won then play from there");
    Check(!CorroborateReplayPlayback(noise,single,noise) &&
          !CorroborateReplayPlayback(single,single,"seek to the first checkpoint then play from there") &&
          !CorroborateReplayPlayback(single,single,"seek to checkpoint one then play from there not that one"),
          "a repeated sound error, occurrence or retraction became an explicit displayed number");
    const auto resume=ParseLocalIntent("go to checkpoint one then resume playback from that checkpoint",reason);
    Check(resume && ConfirmShortVoiceIntent(*resume,"go to check point one then resume play back from that checkpoint") &&
          !ConfirmShortVoiceIntent(*resume,"go to check point one then resume play back from the next checkpoint"),
          "split playback must not relocate the already bound checkpoint");

    const auto next=ParseLocalIntent("take me to the next checkpoint then play the replay",reason);
    Check(next && ConfirmShortVoiceIntent(*next,"take me to the next checkpoint and play the replay") &&
          ConfirmShortVoiceIntent(*next,"take me to the next checkpoint and play from there") &&
          !ConfirmShortVoiceIntent(*next,"take me to the next checkpoint and play") &&
          !ConfirmShortVoiceIntent(*next,"take me to the previous checkpoint and play the replay") &&
          !ConfirmShortVoiceIntent(*next,"take me to the next checkpoint and play the replay then stop") &&
          !ConfirmShortVoiceIntent(*next,"take me to the next checkpoint and start the search"),
          "dependent replay wording was not bounded to the chosen view, event and continuation");
    const auto copyText=QStringLiteral("open the selected history result in a new tab then jump to its checkpoint two");
    const auto copy=ParseLocalIntent(copyText,reason);
    const auto copySpelling=QStringLiteral("open the selected history result in a new tab then jump to it's checkpoint to");
    Check(copy && copy->openedReplaySeek && ConfirmShortVoiceIntent(*copy,copySpelling) &&
          !CorroborateReplayPlayback(copyText,copyText,copyText),
          "a copy dependency was lost or was mistaken for a playback-only action");
    for (const auto &other:{
            QString(copySpelling).replace("checkpoint to","checkpoint for"),
            QString(copySpelling).replace("checkpoint to","first checkpoint"),
            QString(copySpelling).replace("the selected","this elected"),
            QString(copySpelling).replace("the selected","the previous"),
            copySpelling+" in this tab",copySpelling+" then play",copySpelling+" no wait"})
        Check(!ConfirmShortVoiceIntent(*copy,other),"new-tab evidence lost the exact source, ordinal or action");

    const auto scope=QStringLiteral("for passes that modify brake inputs set the window from half a second before the next checkpoint to that checkpoint then go to its end");
    const auto window=ParseLocalIntent(scope,reason);
    const auto witness=QString(scope).replace("brake inputs","break inputs").replace("its end","it's end");
    Check(window && window->passWindow && ConfirmShortVoiceIntent(*window,witness),
          "a named brake input predicate with a window destination lost its spelling witness");
    for (const auto &other:{
            QString(witness).replace("modify break","read break"),
            QString(witness).replace("modify break","modify gas"),
            QString(witness).replace("modify break","break"),
            QString(witness).replace("that checkpoint","the previous checkpoint"),
            QString(witness).replace("it's end","it's start"),
            QString(witness).replace("it's end","the window and"),witness+" then stop"})
        Check(!ConfirmShortVoiceIntent(*window,other),"window speech lost its channel, permission, endpoint or tail");

    const auto compact=QStringLiteral("for brake writing passes except the first matching pass set the window from just before the last checkpoint to that checkpoint then move the playhead to the window end");
    const auto separated=QString(compact).replace("playhead","play head");
    const auto phrase=QString(separated).replace("brake writing","break writing");
    const auto compactPlan=ParseLocalIntent(compact,reason);
    Check(compactPlan && compactPlan->passWindow && ConfirmShortVoiceIntent(*compactPlan,separated) &&
          ConfirmShortVoiceIntent(*compactPlan,phrase) && !ParseLocalIntent(phrase,reason),
          "compact channel qualifier or split playhead lost a guarded window sequence");
    for (const auto &alternative:{
            QString(phrase).replace("break writing","break reading"),
            QString(phrase).replace("break writing","gas writing"),
            QString(phrase).replace("first matching","first enabled"),
            QString(phrase).replace("last checkpoint","first checkpoint"),
            QString(phrase).replace("play head","play ahead"),
            QString(phrase).replace("window end","window start"),phrase+" no wait"})
        Check(!ConfirmShortVoiceIntent(*compactPlan,alternative),
              "a split playhead discarded access, channel, selector, event, endpoint or correction");

    const auto comparison=ParseLocalIntent("compare the selected history result to the loaded comparison car at its first pick up",reason);
    const auto spoken=QStringLiteral("compare this elected history result to the loaded comparison car at it's first pick up");
    Check(comparison && ConfirmShortVoiceIntent(*comparison,spoken) &&
          ConfirmShortVoiceIntent(*comparison,QString(spoken).replace("at it's first","at it first")) &&
          !ConfirmShortVoiceIntent(*comparison,QString(spoken).replace("at it's first","at your first")) &&
          !ConfirmShortVoiceIntent(*comparison,QString(spoken).replace("elected","previous")) &&
          !ConfirmShortVoiceIntent(*comparison,QString(spoken).replace("the loaded comparison car","the current run")) &&
          !ConfirmShortVoiceIntent(*comparison,QString(spoken).replace("first","second")) &&
          !ConfirmShortVoiceIntent(*comparison,spoken+" then start the search"),
          "comparison ownership or subject spelling must not infer the roles, pickup or additional action");
}

void TestReplayPlaybackSequenceLanguage() {
    TestContextualSpeechWitness();
    TestOrderedSpeechEvidence();
    QString reason;
    const auto picked=ParseLocalIntent("Go half a second before it picks up the first checkpoint, then play from there.",reason);
    Check(picked && picked->action==LocalAction::Seek &&
          picked->replayEvent==ReplayEventReference{ReplayEventKind::First,0,-500} &&
          picked->replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent &&
          NeedsIndependentShortVoice(*picked),"natural event-offset-then-play route did not fully bind");
    Check(ConfirmShortVoiceIntent(*picked,"jump to five hundred milliseconds before the first checkpoint and then resume playback"),
          "equivalent literal and contextual verbs should bind the same sequence");
    for (const auto *text:{
        "go to half a second before the first checkpoint",
        "go to five seconds before the first checkpoint then play",
        "go to half a second before the last checkpoint then play",
        "go to half a second before the first checkpoint then pause",
        "go to half a second before the first checkpoint then play no wait",
        "go to half a second before the first checkpoint then play then pause",
        "go to half a second before the first checkpoint then start the search"}) {
        Check(!ConfirmShortVoiceIntent(*picked,QString::fromLatin1(text)),
              "speech witness lost the explicit continuation, changed context or dropped a correction");
    }
    const auto punctuation=ParseLocalIntent("Seek to checkpoint one, and then play from there",reason);
    Check(punctuation && punctuation->replayEvent==ReplayEventReference{ReplayEventKind::Number,1,0} &&
          punctuation->replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent,
          "punctuated explicit dependency lost its bound checkpoint");
    const auto deictic=ParseLocalIntent("Jump to the last checkpoint. Then play from that one",reason);
    Check(deictic && deictic->replayEvent==ReplayEventReference{ReplayEventKind::Last,0,0} &&
          deictic->replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent,
          "closed deictic continuation lost its already bound checkpoint");
    const auto unsupported=ParseLocalIntent("Go to the first checkpoint then start the search",reason);
    Check(!unsupported && !reason.isEmpty(),"unsupported ordered tail unexpectedly routed to a partial seek");
}

void TestCheckpointComparisonLanguage() {
    QString reason;
    const auto exact=ParseLocalIntent("How far ahead was the selected History run at the first checkpoint compared with the loaded Comparison car?",reason);
    Check(exact && exact->action==LocalAction::CompareFirstPickup && LocalActionEffect(exact->action)==LocalEffect::Read &&
          exact->pickupReference==LocalPickupReference::LoadedComparisonCar && NeedsIndependentShortVoice(*exact) &&
          ConfirmShortVoiceIntent(*exact,"compare the selected history run with the comparison car at the first checkpoint") &&
          ConfirmShortVoiceIntent(*exact,"how far ahead was the selected history run at the first checkpoint compared with a loaded comparison car"),
          "named sampled-clock comparison did not identify one exact native reference");
    const auto unnamed=ParseLocalIntent("How far ahead was the selected History run at the first checkpoint?",reason);
    const auto reply=ParseLocalIntent("The Comparison car.",reason);
    Check(unnamed && unnamed->pickupReference==LocalPickupReference::Unspecified &&
          reply && reply->pickupReference==LocalPickupReference::ClarificationReply &&
          !ConfirmShortVoiceIntent(*exact,"the comparison car") &&
          !ConfirmShortVoiceIntent(*exact,"how far ahead was the selected history run at the first checkpoint"),
          "independent witness guessed a name or ran a clarification without context");
    for (const auto *phrase : {"compare the selected history result with base at the first checkpoint",
                               "compare the latest history result with the comparison car at the first checkpoint",
                               "compare the selected history run with the comparison car at the finish",
                               "how far ahead was the selected history run at the second checkpoint compared with the loaded comparison car",
                               "compare the selected history run with the comparison car at the first checkpoint no wait",
                               "compare the selected history run with the comparison car at the first checkpoint and keep it",
                               "open the comparison car"}) {
        const auto text=QString::fromLatin1(phrase);
        const auto parsed=ParseLocalIntent(text,reason);
        Check((!parsed || parsed->action!=LocalAction::CompareFirstPickup) && !ConfirmShortVoiceIntent(*exact,text),
              "alternate reference, clock, selection, operation, or correction passed comparison");
    }
}

void TestOpenedReplaySequenceLanguage() {
    QString reason;
    const auto exact=ParseLocalIntent("Open the selected completed History result in a new tab. Then go to its first checkpoint.",reason);
    Check(exact && exact->action==LocalAction::OpenHistoryCopy && exact->openedReplaySeek &&
          exact->openedReplaySeek->kind==ReplayEventKind::First &&
          ConfirmShortVoiceIntent(*exact,"copy the selected history result to a new tab then jump to its first checkpoint") &&
          ConfirmShortVoiceIntent(*exact,"open the selected completed history result in a new tab then go to it's first checkpoint"),
          "normalized create→checkpoint plan is not a typed dependency");
    for (const auto *tail:{"then go to its last checkpoint","then go to its checkpoint",
                          "then go to its checkpoint two","and then go to the first checkpoint in the new tab"}) {
        const auto altered=ParseLocalIntent(QStringLiteral("open the selected history result in a new tab ")+tail,reason);
        Check(altered && altered->openedReplaySeek,"explicit bounded new-tab pickup variant did not parse");
    }
    for (const auto *text: {"open the selected history result in a new tab",
                           "open the selected history result in a new tab then go to its last checkpoint",
                           "open the selected history result in a new tab then go to its checkpoint two",
                           "open the selected history result in a new tab then go to the first checkpoint in this tab",
                           "open the selected history result in a new tab then go to that checkpoint in the source",
                           "open the selected history result in a new tab then start search",
                           "open the selected history result in a new tab then go to its first checkpoint no wait",
                           "open the current best result in a new tab then go to its first checkpoint",
                           "open the selected history result in a new tab and go to finish",
                           "open the selected history result in a new tab then go to its first checkpoint then play"})
        Check(!ConfirmShortVoiceIntent(*exact,QString::fromLatin1(text)),
              "a dropped tail, different reference, unsupported side effect or correction became the exact plan");
}

void TestHistoryCopyLanguage() {
    QString reason;
    const auto exact=ParseLocalIntent("Open the selected history result in a new tab.",reason);
    Check(exact && exact->action==LocalAction::OpenHistoryCopy && LocalActionEffect(exact->action)==LocalEffect::Create &&
          NeedsIndependentShortVoice(*exact) && ConfirmShortVoiceIntent(*exact,"copy the selected history result to a new tab"),
          "explicit local History copy did not have a dedicated independently verified action");
    for (const auto *phrase : {"open the current best result in a new tab", "open that result",
                               "open the selected history result in this tab", "keep the selected result",
                               "open the selected result in a new tab and delete the original",
                               "open the selected result in a new tab no wait", "open /tmp/best.txt"}) {
        const auto text=QString::fromUtf8(phrase);
        const auto parsed=ParseLocalIntent(text,reason);
        Check((!parsed || parsed->action!=LocalAction::OpenHistoryCopy) && !ConfirmShortVoiceIntent(*exact,text),
              "unrequested file, live result, replacement or compound became a History copy");
    }
}

void TestStrategySettings() {
    using namespace forevertas;
    Fixture fixture;
    LocalControl control(fixture.tabs(), [] { return true; });  // this read never acquires edit permission
    const auto setPromotion = [&](const char *literal) {
        fixture.controller().setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"), QString::fromLatin1(literal));
    };
    setPromotion("false");
    QString problem;
    const auto inspection = ParseLocalIntent(QStringLiteral("show the active strategy's settings"), problem);
    const auto typographic = ParseLocalIntent(QStringLiteral("show the active strategy’s settings"), problem);
    Check(inspection && inspection->action == LocalAction::StrategySettings && typographic &&
          typographic->action == LocalAction::StrategySettings &&
          LocalActionEffect(inspection->action) == LocalEffect::Read, "strategy wasn't a normal read action");
    auto *const tab = fixture.tabs().current();
    const auto settings = tab->setup()->values();
    const auto revision = tab->setup()->revision();
    const int baseRevision = tab->tas()->baseRevision();
    const auto reply = control.stageSpeech(control.begin(), QStringLiteral("show the active strategy settings"), .99);
    const auto data = reply.value(QStringLiteral("data")).toMap();
    const auto fields = data.value(QStringLiteral("settings")).toList();
    const auto first = fields.value(0).toMap();
    Check(Status(reply) == "ok" && Ticket(reply).isEmpty() && reply.value("command") == "search.strategy_settings" &&
          reply.value("brief").toString() == QStringLiteral("Basic bruteforce · Build on best off"),
          "scoped voice result needed a review or lost the visible value");
    Check(data.value("scope") == "selected-setup" &&
          data.value("strategy_id") == QString::fromLatin1(kBasicBruteForceSearchId) &&
          fields.size() == 1 && first.value("key") == "autoPromoteBest" && first.value("value") == "Off",
          "did not read actual stored option instead of default");
    Check(tab->setup()->revision() == revision && tab->setup()->values() == settings &&
          tab->tas()->baseRevision() == baseRevision && !fixture.controller().running() &&
          fixture.controller().searchSerial() == 0 && !control.canUndoPassEdit(), "read changed native state");
    Check(Status(control.stageSpeech(control.begin(), QStringLiteral("show strategy settings"), .91)) == "proposal",
          "uncertain acoustic output exercised native source");
    Check(!ParseLocalIntent(QStringLiteral("show strategy settings then start search"), problem) &&
          !ParseLocalIntent(QStringLiteral("don't show strategy settings"), problem),
          "negation or qualified read partly executed");

    const auto staleSetup = control.begin();
    setPromotion("true");
    setPromotion("false");
    Check(Status(control.submit(staleSetup, QStringLiteral("show strategy settings"))) == "stale",
          "an edit/revert reused the old gesture scope");
    const auto recent = Send(control, QStringLiteral("show strategy settings"));
    Check(Status(recent) == "ok", "a fresh action couldn't read selected setup");
    setPromotion("private_secret_token");
    Check(fixture.controller().searchAlgorithmSettings().value("autoPromoteBest") == "private_secret_token",
          "test did not seed the malformed scalar");
    const auto withheld = Send(control, QStringLiteral("show strategy settings"));
    Check(Status(withheld) == "ok" && !withheld.value("message").toString().contains("private_secret_token") &&
          withheld.value("data").toMap().value("settings").toList()[0].toMap().value("value").toString().isEmpty(),
          "a malformed registered setting leaked user content");
    setPromotion("false");

    const auto staleTab = control.begin();
    const auto another = fixture.tabs().newTab();
    fixture.controller().setSearchAlgorithmId(QString::fromLatin1(kTreeSearchId));
    fixture.controller().setSearchAlgorithmSetting(QStringLiteral("segmentCount"), QStringLiteral("7"));
    Check(another == fixture.tabs().currentIndex() &&
          Status(control.submit(staleTab, QStringLiteral("show strategy settings"))) == "stale",
          "tab switch reused earlier context");
    const auto other = Send(control, QStringLiteral("show strategy settings"));
    const auto otherData = other.value("data").toMap();
    Check(Status(other) == "ok" && otherData.value("strategy_id") == QString::fromLatin1(kTreeSearchId) &&
          other.value("brief").toString().contains("7 segments") &&
          other.value("message").toString().contains("Segments: 7") &&
          otherData.value("settings").toList().size() == 12, "second tab did not show its live native strategy");
    fixture.tabs().setCurrentIndex(0);
    Check(Send(control, QStringLiteral("show strategy settings")).value("data").toMap().value("strategy_id") ==
          QString::fromLatin1(kBasicBruteForceSearchId), "read the other tab's options");
}

void TestCurrentBest() {
    using namespace forevertas;
    QString problem;
    const auto parsed = ParseLocalIntent(QStringLiteral("What is the current search’s best result?"), problem);
    Check(parsed && parsed->action == LocalAction::CurrentBest && LocalActionEffect(parsed->action) == LocalEffect::Read,
          "current result was not an ordinary read action");
    Check(!ParseLocalIntent(QStringLiteral("show current best result then keep it"), problem) &&
          !ParseLocalIntent(QStringLiteral("not the current best result"), problem), "unsupported tail changed the read");
    Fixture fixture;
    LocalControl control(fixture.tabs(), [] { return true; });
    const auto missing = control.stageSpeech(control.begin(), QStringLiteral("show current best result"), 1);
    Check(Status(missing) == "blocked" && missing.value("command") == "search.current_best" &&
          !fixture.controller().running() && fixture.controller().searchSerial() == 0,
          "an absent job created a result or started a search");

    LocalResultContext ctx;
    ctx.tabId = "tab"; ctx.tasId = "tas"; ctx.mapKey = "map"; ctx.runId = "preview";
    ctx.setupRevision = 8; ctx.searchSerial = 11; ctx.baseRevision = 3;
    ctx.currentJobToken = "current"; ctx.historySessionToken = "old";
    ctx.currentOwner = {"tas","map","tab",11};
    ctx.historyOwner = {"tas","map","other-tab",2};
    ctx.running = true;
    const LocalCurrentResultScope bound{ctx.tabId,ctx.tasId,ctx.mapKey,ctx.runId,8,11,3};
    SearchRequest request{"",""};
    SearchLiveUpdate live;
    live.bestScore = 19456789123.;
    live.iterations = 1;
    live.winnerSource = SearchWinnerSource::Baseline;
    request.evaluationTarget.id = kPreciseFinishTimeEvaluationId;
    const auto native = SearchSessionStore::LiveRow(request,4,live,3);
    const auto inspect = [&](const QVariantMap &row) {
        return DescribeLocalCurrentResult(ReadLocalCachedResults(ctx,row,{},-1,false,false),bound);
    };
    const auto base = inspect(native);
    const auto data = base.value("data").toMap();
    Check(Status(base) == "ok" && data.value("winner") == "baseline" && data.value("direction") == "lower" &&
          data.value("unit") == "s" && base.value("brief").toString().contains("19.456789123 s"),
          "native finish time, direction or baseline were invented");
    auto preMutation = native;
    preMutation.insert("attemptsExact","0");
    Check(Status(inspect(preMutation)) == "blocked", "a potentially partial baseline was displayed");
    auto noOrigin = native;
    noOrigin.remove("winnerSource");
    Check(Status(inspect(noOrigin)) == "blocked", "a missing winner tag was inferred from attempts");
    auto invalid = native;
    invalid.remove("metrics");
    Check(Status(inspect(invalid)) == "blocked", "incomplete result became valid");

    live.winnerSource = SearchWinnerSource::Mutation;
    live.bestScore = 142.;
    request.evaluationTarget.id = kVelocityEvaluationId;
    auto speed = SearchSessionStore::LiveRow(request,4,live,2);
    const auto mutation = inspect(speed);
    const auto faster = mutation.value("data").toMap();
    Check(Status(mutation) == "ok" && faster.value("winner") == "mutation" &&
          faster.value("direction") == "higher" && faster.value("unit") == "km/h" &&
          std::abs(faster.value("value").toDouble() - 511.2) < 1e-10 &&
          mutation.value("brief").toString().contains("older base"), "native higher-scored result was misreported");
    auto snapshot = ReadLocalCachedResults(ctx,speed,{},-1,false,false);
    ++snapshot.context.searchSerial;
    Check(Status(DescribeLocalCurrentResult(snapshot,bound)) == "stale", "a new job reused the old ticket");
    snapshot = ReadLocalCachedResults(ctx,speed,{},-1,false,false);
    snapshot.context.tabId = "other-tab";
    Check(Status(DescribeLocalCurrentResult(snapshot,bound)) == "stale", "another tab's result was reported");
    auto history = speed;
    history.insert("running",false);
    history.insert("inputFile","secret-history-input.txt");
    snapshot = ReadLocalCachedResults(ctx,{},QVariantList{history},4,false,false);
    Check(snapshot.completed.size() == 1 && Status(DescribeLocalCurrentResult(snapshot,bound)) == "blocked",
          "current-best silently substituted selected History");
    ctx.running = false;
    Check(Status(inspect(speed)) == "blocked", "mixed live/completed epoch was reported");
    speed.insert("running",false);
    const auto retained = inspect(speed);
    Check(Status(retained) == "ok" && retained.value("data").toMap().value("phase") == "last-retained" &&
          retained.value("brief").toString().startsWith("Last retained"), "retained result sold as live");
    ctx.running = true;

    request.evaluationTarget.id = kScriptedTargetEvaluationId;
    request.evaluationTarget.settings["script"] = "PRIVATE_EXPRESSION\nSECOND_EXPR";
    live.metricValues = {14.,12.};
    live.objectiveScores = {2.,5.};
    auto scripted = SearchSessionStore::LiveRow(request,4,live,3);
    const auto firstObjective = inspect(scripted);
    Check(Status(firstObjective) == "ok" && firstObjective.value("data").toMap().value("value").toDouble() == 2. &&
          firstObjective.value("brief").toString().contains("Objective 1 score") &&
          !firstObjective.value("message").toString().contains("PRIVATE_EXPRESSION"),
          "Script used the display metric, guessed the winner, or leaked expression text");
    auto columns = scripted.value("columns").toList();
    auto first = columns.front().toMap();
    first.insert("objective",1);
    columns.front() = first;
    scripted.insert("columns",columns);
    Check(Status(inspect(scripted)) == "blocked", "secondary script objective was presented as the first");
}

void TestHistoryTabRoundtrip(){
    Fixture fixture; auto &tabs=fixture.tabs(); auto *a=tabs.current();
    int ai=tabs.currentIndex();EditHistory h;h.setTabSources(a);QCoreApplication::processEvents();h.reset();
    const auto old=a->controller()->simulationHorizonMs();
    QString changed=old=="1810"?"1840":"1810";const auto steps=h.recordedSteps();
    a->controller()->setSimulationHorizonMs(changed);h.flush();h.markVoiceStep(steps,a->id(),"change horizon");
    Check(h.voiceStep(a->id(),true)=="change horizon","fixture did not mark its voice edit");
    int bi=tabs.newTab();auto *b=tabs.current();h.setTabSources(b);QCoreApplication::processEvents();
    Check(h.voiceStep(b->id(),true).isEmpty(),"voice undo crossed into tab B");
    tabs.setCurrentIndex(ai);h.setTabSources(a);QCoreApplication::processEvents();
    Check(h.voiceStep(a->id(),true)=="change horizon" && h.undo() && a->controller()->simulationHorizonMs()==old,"A-B-A lost its own undo");
    tabs.setCurrentIndex(bi);h.setTabSources(b);QCoreApplication::processEvents();
    tabs.setCurrentIndex(ai);h.setTabSources(a);QCoreApplication::processEvents();
    Check(h.voiceStep(a->id(),false)=="change horizon" && h.redo() && a->controller()->simulationHorizonMs()==changed,"A-B-A lost its own redo");
    tabs.setCurrentIndex(bi);h.setTabSources(b);QCoreApplication::processEvents();a->controller()->setSimulationHorizonMs("2330");
    tabs.setCurrentIndex(ai);h.setTabSources(a);QCoreApplication::processEvents();
    Check(h.voiceStep(a->id(),true).isEmpty() && !h.canRedo(),"hidden edit inherited an obsolete voice receipt");
}
void TestBuildOnBest() {
    using namespace forevertas;
    Fixture fixture;
    auto &search = fixture.controller();
    LocalControl dot(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&fixture.viewer());
    dot.bindHistory(&history);
    const auto key = QStringLiteral("configuration/search/basic-brute-force/autoPromoteBest");
    search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kBasicBruteForceSearchId));
    search.setup()->remove(key);  // isolated fixture: start at the genuine absent factory override
    search.reloadSetup();
    history.reset();
    const auto before = search.setup()->values();
    const auto source = search.tas()->baseRevision();
    const auto initial = search.localBasicBuildOnBest();
    const auto off = QStringLiteral("turn off build on best for the active strategy");
    const auto on = QStringLiteral("turn on build on best");
    Check(initial && initial->enabled && !initial->stored.isValid(), "factory state was not really unset");
    QString reason;
    const auto disarm = ParseLocalIntent(off,reason);
    Check(disarm && disarm->action == LocalAction::BuildOnBest && disarm->integer == 0 &&
          LocalActionEffect(disarm->action) == LocalEffect::Undoable && NeedsIndependentShortVoice(*disarm) &&
          ConfirmShortVoiceIntent(*disarm,QStringLiteral("disable build on each new best")) &&
          !ConfirmShortVoiceIntent(*disarm,on) &&
          !ConfirmShortVoiceIntent(*disarm,off + " no wait"), "opposite or cancelled witness admitted");
    Check(!ParseLocalIntent(QStringLiteral("don't turn on build on best"),reason) &&
          !ParseLocalIntent(on + QStringLiteral(" and start the search"),reason) &&
          !ParseLocalIntent(QStringLiteral("toggle build on best"),reason), "unsupported or relative edit admitted");

    const auto early = dot.stageSpeech(dot.begin(),off,1.);
    Check(Status(early) == "prepared" && search.setup()->values() == before && !history.canUndo() &&
          Status(dot.finishGuided(Ticket(early))) == "stale" && search.setup()->values() == before,
          "committed before the real visible-stage acknowledgment");
    const auto fresh = dot.stageSpeech(dot.begin(),off,1.);
    const auto ticket = Ticket(fresh);
    Check(Status(fresh) == "prepared" && !dot.visitGuidedBuildOnBest(ticket,"tree-search",true) &&
          !dot.visitGuidedBuildOnBest(ticket,"basic-brute-force",false) &&
          dot.visitGuidedBuildOnBest(ticket,"basic-brute-force",true) &&
          !dot.visitGuidedBuildOnBest(ticket,"basic-brute-force",true) && search.setup()->values() == before,
          "wrong, repeated or merely provisional anchor edited settings");
    auto expected = before;
    expected.insert(key,QStringLiteral("false"));
    const auto oldRevision = search.setup()->revision();
    Check(Status(dot.finishGuided(ticket)) == "ok" && search.setup()->values() == expected &&
          search.setup()->revision() == oldRevision + 1 && history.canUndo() && !search.running() &&
          search.tas()->baseRevision() == source, "exactly one native pin did not commit");
    Check(history.undo() && search.setup()->values() == before && !search.setup()->contains(key) &&
          !history.canUndo() && history.canRedo(), "one undo did not restore the physically absent override");
    Check(history.redo() && search.setup()->values() == expected && history.undo() &&
          search.setup()->values() == before, "scoped redo or second inverse changed unrelated settings");
    Check(Status(dot.stageSpeech(dot.begin(),on,1.)) == "ok" && search.setup()->values() == before &&
          !history.canUndo(), "an already-correct setting generated a write or history");
    Check(Status(dot.submitSpeech(dot.begin(),off,.91)) == "proposal" && search.setup()->values() == before,
          "uncertain speech changed an option");
    Check(Status(dot.submitSpeech(dot.begin(),off,1.)) == "ok" && search.setup()->values() == expected &&
          history.undo() && search.setup()->values() == before, "approved reduced-motion route wasn't an exact edit");
    Check(Status(Send(dot,off)) == "ok" && search.setup()->values() == expected &&
          history.undo() && search.setup()->values() == before, "typed route didn't use the same one-step edit");

    Check(Status(Send(dot,off)) == "ok" && history.undo(), "cannot prepare scoped redo interruption");
    bool resetDuringRedo = false;
    QObject historyObserver;
    QObject::connect(&history,&EditHistory::stateChanged,&historyObserver,[&] {
        if (!resetDuringRedo && history.restoring()) { resetDuringRedo = true; history.reset(); }
    });
    Check(!history.redo() && resetDuringRedo && search.setup()->values() == before &&
          !history.canUndo() && !history.canRedo(), "a synchronous history reset made a stale redo apply");

    const auto staged = dot.stageSpeech(dot.begin(),off,1.);
    const auto stagedTicket = Ticket(staged);
    Check(dot.visitGuidedBuildOnBest(stagedTicket,"basic-brute-force",true), "cannot stage ABA challenge");
    bool changed = false;
    QObject observer;
    QObject::connect(&history,&EditHistory::stateChanged,&observer,[&] {
        if (changed || history.gestureDepth() != 1) return;
        changed = true;
        search.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"),QStringLiteral("false"));
        search.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"),QStringLiteral("true"));
    });
    Check(Status(dot.finishGuided(stagedTicket)) == "stale" && changed && search.localBasicBuildOnBest()->enabled,
          "synchronous human ABA was overwritten after beginGesture");
    const auto pending = dot.stageSpeech(dot.begin(),off,1.);
    fixture.tabs().newTab();
    fixture.tabs().setCurrentIndex(0);
    Check(Status(dot.finishGuided(Ticket(pending))) == "stale" && search.localBasicBuildOnBest()->enabled,
          "switched tab applied to the old setup");
    search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kTreeSearchId));
    const auto unsupported = search.setup()->values();
    Check(Status(Send(dot,off)) == "blocked" && search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId) &&
          search.setup()->values() == unsupported, "a different installed strategy was silently switched or altered");
    search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kBasicBruteForceSearchId));
    search.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"),QStringLiteral("corrupt"));
    const auto invalid = search.setup()->values();
    Check(Status(Send(dot,on)) == "blocked" && search.setup()->values() == invalid,
          "non-Boolean native data was silently replaced");
}

#ifdef FOREVERTAS_LOCAL_VOICE
void TestPackagedVoiceModel() {
    using forevertas::app::LocalVoice;
    QTemporaryDir root;
    Check(root.isValid(), "temporary voice prefix");
    const auto bin = root.filePath(QStringLiteral("bin"));
    const auto model=root.filePath("dev-small-en");
    Check(LocalVoice::modelPath(bin,{}).isEmpty(),"no unverified model at startup");
    Check(LocalVoice::modelPath(bin,model).isEmpty(),"missing explicit model must be refused");
    Check(QDir().mkpath(model),"stage dev model skeleton");
    for(const char *name:{"frontend.model.ort","frontend.weights.ort","encoder.ort","adapter.ort","cross_kv.ort","decoder_kv.ort","streaming_config.json","tokenizer.bin"}){
        QFile f(QDir(model).filePath(QString::fromLatin1(name)));Check(f.open(QFile::WriteOnly),"stage local shape");
    }
    Check(LocalVoice::modelPath(bin,model)==model,"explicit local model override");
    Check(LocalVoice::modelPath(bin,QStringLiteral("")).isEmpty(),"empty override disabled");
    Check(LocalVoice::modelPath(bin,QStringLiteral("relative")).isEmpty(),"no working directory search");
    Check(LocalVoice::modelPath(bin,{}).isEmpty(),"cached model must be verified by installer, not inferred");

}
#endif

void TestLanguage() {
    for (const auto *nested : {"go to the third checkpoint in the other tab", "go to checkpoint two in the original tab"}) {
        QString problem;
        Check(!ParseLocalIntent(QString::fromLatin1(nested), problem), "nested replay request became a tab name");
    }
#ifdef FOREVERTAS_LOCAL_VOICE
    TestPackagedVoiceModel();
#endif
    QString reason;
    std::set<QString> ids;
    for (const QString &example : LocalExamples({}, 200)) {
        const auto intent = ParseLocalIntent(example, reason);
        Check(intent.has_value(), "a proposed example cannot be parsed");
        Check(ids.insert(QString::fromLatin1(LocalActionId(intent->action))).second,
              "duplicate examples for the same action");
    }
    const auto notify = ParseLocalIntent("ping me at five thousand attempts", reason);
    Check(notify && notify->action == LocalAction::AttemptAlert && notify->integer == 5000 &&
          NeedsIndependentShortVoice(*notify) && ConfirmShortVoiceIntent(*notify, "notify me at 5000 iterations") &&
          !ConfirmShortVoiceIntent(*notify, "ping me at five hundred attempts") &&
          !ConfirmShortVoiceIntent(*notify, "restart the search after five thousand attempts"),
          "one-shot threshold or independent corroboration");
    for (const char *phrase : {"ping me at zero attempts", "ping me at 1.5 attempts",
                               "ping me at 50 more attempts", "ping me at 1000 attempts no wait",
                               "notify me at 200 attempts or stop", "ping me at 1000000000 iterations"})
        Check(!ParseLocalIntent(QString::fromLatin1(phrase), reason), "unsafe attempt alert accepted");
    const auto namedExport = ParseLocalIntent("export the best inputs as finish run", reason);
    Check(namedExport && namedExport->action == LocalAction::ExportBest && namedExport->argument == "finish run" &&
          NeedsIndependentShortVoice(*namedExport) && ConfirmShortVoiceIntent(*namedExport, "save best inputs as finish run") &&
          !ConfirmShortVoiceIntent(*namedExport, "export the best inputs as final run") &&
          !ConfirmShortVoiceIntent(*namedExport, "export the best inputs"),
          "the destination label must be corroborated too");
    for (const char *phrase : {"save best inputs as ../oops", "export best inputs as box\\name",
                               "export best inputs as c:test", "export best inputs as test dot txt",
                               "export the best inputs as a then stop", "export the best inputs as run slash two",
                               "export the best inputs as no wait", "export best inputs as draft cancel",
                               "export best inputs as 1 2 3 4 5 6", "save best inputs as run and play"})
        Check(!ParseLocalIntent(QString::fromLatin1(phrase), reason), "unsafe export label entered the registry");
    const auto group = ParseLocalIntent("open history search one", reason);
    Check(group && group->action == LocalAction::HistorySelect && group->argument == "search" &&
          NeedsIndependentShortVoice(*group) && ConfirmShortVoiceIntent(*group, "select history search 1") &&
          !ConfirmShortVoiceIntent(*group, "select history result 1") &&
          !ConfirmShortVoiceIntent(*group, "open history search 2"), "History group and position must match");
    Check(ids.size() == 133, "an action lost its example");
    const auto spoken = ParseLocalIntent(QStringLiteral(" Can you please go to checkpoint three? "), reason);
    Check(spoken && spoken->action == LocalAction::Seek && spoken->argument == QStringLiteral("checkpoint 3"),
          "spoken checkpoint normalization");
    const auto backward = ParseLocalIntent(QStringLiteral("step back four ticks"), reason);
    Check(backward && backward->integer == -4, "signed frame step");
    for (const auto &pair : std::initializer_list<std::pair<QLatin1String, int>>{
            {QLatin1String("three"), 3}, {QLatin1String("thirteen"), 13},
            {QLatin1String("thirty"), 30}, {QLatin1String("forty-two"), 42},
            {QLatin1String("one hundred and two"), 102}}) {
        const auto cmd = QStringLiteral("step back %1 ticks").arg(pair.first);
        const auto exact = ParseLocalIntent(cmd, reason);
        Check(exact && exact->integer == -pair.second &&
              NeedsIndependentShortVoice(*exact) && ConfirmShortVoiceIntent(*exact, cmd),
              "complete spoken integer did not resolve on the same tick unit");
        Check(!ConfirmShortVoiceIntent(*exact, QStringLiteral("step back %1 seconds").arg(pair.first)) &&
              !ConfirmShortVoiceIntent(*exact, QStringLiteral("step back")) &&
              !ConfirmShortVoiceIntent(*exact, QStringLiteral("step %1 ticks").arg(pair.first)),
              "a shortcut, unit or direction mismatch was admitted");
    }
    const auto three = ParseLocalIntent(QStringLiteral("step back three ticks"), reason);
    const auto thirty = ParseLocalIntent(QStringLiteral("step back thirty ticks"), reason);
    Check(three && thirty && !ConfirmShortVoiceIntent(*three, QStringLiteral("step back thirty ticks")) &&
          ConfirmShortVoiceIntent(*three, QStringLiteral("step back three tex")) &&
          !ConfirmShortVoiceIntent(*thirty, QStringLiteral("step back three tax")), "independent count drift");
    const auto press = ParseLocalIntent(QStringLiteral("press left at thirty seconds"), reason);
    Check(press && press->argument == "30.00 press left" &&
          !ConfirmShortVoiceIntent(*press, QStringLiteral("press left at three seconds")) &&
          ConfirmShortVoiceIntent(*press, QStringLiteral("press left at thirty seconds")), "input witness changed clock");
    const auto cp = ParseLocalIntent(QStringLiteral("Go at checkpoint time."), reason);
    const auto alias = ParseLocalIntent(QStringLiteral("go to when it picks up the checkpoint"), reason);
    const auto previousTick = ParseLocalIntent(QStringLiteral("just before the last checkpoint"), reason);
    const auto next = ParseLocalIntent(QStringLiteral("go to one second before the next checkpoint"), reason);
    const auto finish = ParseLocalIntent(QStringLiteral("go to the finish line"), reason);
    Check(cp && cp->replayEvent && cp->replayEvent->kind == ReplayEventKind::Only &&
          alias && alias->replayEvent == cp->replayEvent &&
          ConfirmShortVoiceIntent(*cp, QStringLiteral("go to when it picks up the check point")) &&
          !ConfirmShortVoiceIntent(*cp, QStringLiteral("go to checkpoint two")), "typed checkpoint reference drift");
    Check(previousTick && previousTick->replayEvent &&
          previousTick->replayEvent->kind == ReplayEventKind::Last && previousTick->replayEvent->offsetMs == -10 &&
          next && next->replayEvent && next->replayEvent->kind == ReplayEventKind::Next &&
          next->replayEvent->offsetMs == -1000 && finish && finish->replayEvent &&
          finish->replayEvent->kind == ReplayEventKind::Finish, "event offset or finish semantics changed");
    Check(!ParseLocalIntent(QStringLiteral("do not go at checkpoint time"), reason), "negated checkpoint permitted");

    const auto ms = ParseLocalIntent(QStringLiteral("set search end to 1230ms"), reason);
    Check(ms && ms->integer == 1230, "ms clock");
    const auto seconds = ParseLocalIntent(QStringLiteral("set horizon to 2.50 seconds"), reason);
    Check(seconds && seconds->integer == 2500, "seconds clock");
    const auto rate = ParseLocalIntent(QStringLiteral("set playback speed to 50%"), reason);
    Check(rate && rate->rate == 0.5, "percentage speed");
    const auto fullRate = ParseLocalIntent(QStringLiteral("speed 100 percent"), reason);
    Check(fullRate && fullRate->rate == 1, "full percentage speed");
    const auto half = ParseLocalIntent(QStringLiteral("set playback speed to zero point five"), reason);
    Check(half && half->rate == .5, "spoken decimal");
    const auto timed = ParseLocalIntent(QStringLiteral("press left at one second"), reason);
    Check(timed && timed->argument == QLatin1String("1.00 press left"), "spoken timed input");
    const auto raw = ParseLocalIntent(QStringLiteral("add input 1000 press left"), reason);
    Check(raw && raw->argument == QLatin1String("1000 press left"), "native script clock changed");
    const auto span = ParseLocalIntent(QStringLiteral("press left at 1-3s"), reason);
    Check(span && span->argument == QLatin1String("1.00-3.00 press left"), "spoken range clock");
    const auto steer = ParseLocalIntent(QStringLiteral("steer -3000 at 2.50"), reason);
    Check(steer && steer->argument == QStringLiteral("2.50 steer -3000"), "typed input conversion");
    for (const char *bad : {"", "stop", "start", "yes", "confirm", "delete all", "open /tmp/example", "speed nan",
                            "set speed to 51", "speed 0", "speed -1", "speed 0.5x and run", "tab 0", "play\npause",
                            "set search end to 1.235s", "horizon 1000", "horizon 0ms", "horizon 9999999999s",
                            "seek 99999999999999999999", "step back 0 ticks", "go to tab 0",
                            "press right at 3.141", "add input 1.12 steer 65537", "add input 0 press up # ignore",
                            "add input 1 press up; stop search", "add input 0 press up\n0 press down"}) {
        const auto intent = ParseLocalIntent(QString::fromLatin1(bad), reason);
        if (intent) std::cerr << "unexpected match: " << bad << '\n';
        Check(!intent && !reason.isEmpty(), "incomplete, unsafe, ambiguous or malformed command accepted");
    }
    // A seek gets one whole place. Leftover words are refused, never passed on
    // as a partly understood request (grammar bench multi-step requests).
    for (const char *rest : {"go to tab three and tell me how the search is doing",
                             "jump to the next checkpoint go back ten ticks and play at half speed",
                             "go to tick four hundred and twenty and pause there",
                             "go to checkpoint two then step back four ticks and pause",
                             "go to 30 and start the search", "jump to finish please and stop search",
                             "go to the moon", "go to the end and play",
                             "help with steering and start the search", "explain search end then stop search"}) {
        const auto intent = ParseLocalIntent(QString::fromLatin1(rest), reason);
        if (intent) std::cerr << "partly parsed: " << rest << " -> " << LocalActionId(intent->action) << ' '
                              << intent->argument.toStdString() << '\n';
        Check(!intent && !reason.isEmpty(), "a request with leftover words was partly accepted");
    }
    for (const auto &[said, target] : std::initializer_list<std::pair<const char *, const char *>>{
            {"go to tick four hundred and twenty", "tick 420"}, {"go to 1:02.35", "1:02.35"},
            {"jump to eight point seven eight seconds", "8.78"}, {"go to the end", "end"},
            {"go to the start", "start"}, {"skip to +2", "+2"}, {"go to 50%", "50%"},
            {"go to next checkpoint", "next checkpoint"}, {"previous checkpoint", "previous checkpoint"}}) {
        const auto intent = ParseLocalIntent(QString::fromLatin1(said), reason);
        if (!intent || intent->action != LocalAction::Seek || intent->argument != QLatin1String(target))
            std::cerr << "seek changed: " << said << " -> " << (intent ? intent->argument.toStdString() : reason.toStdString()) << '\n';
        Check(intent && intent->action == LocalAction::Seek && intent->argument == QLatin1String(target),
              "a whole seek target was refused or rewritten");
    }
    Check(!ParseLocalIntent(QString(257, u'x'), reason), "length budget");
    Check(!ParseLocalIntent(QStringLiteral("play\0stop"), reason), "embedded NUL");
}

const QString kBrake = QStringLiteral("disable all passes that modify brake inputs");
const QString kBrakeSubset = QStringLiteral("disable brake-writing passes except the first matching one");
const QString kBrakeSubsetSpoken = QStringLiteral("disable brake writing passes except the first matching one");

QVariantList WithBrakeExceptFirstOff(QVariantList before) {
    for (const int index:{3,4}) {
        auto row=before.at(index).toMap();
        row.insert(QStringLiteral("enabled"),false);
        before[index]=row;
    }
    return before;
}

QVariantList BrakeFixture(SearchController &s) {
    for (int i = static_cast<int>(s.modifierPasses().size()) - 1; i >= 0; --i) s.removeModifierPass(i);
    for (const char *id : {"random-steering", "input-deletion", "input-insertion",
                           "input-deletion", "existing-event-perturbation", "existing-event-perturbation",
                           "smooth-steering", "input-deletion", "input-insertion", "existing-event-perturbation"})
        s.addModifierPass(QString::fromLatin1(id));
    s.setModifierPassSetting(1, "accelerateEnabled", "true"); // Gas and Accelerate but no Brake
    s.setModifierPassId(2, "input-deletion");
    s.setModifierPassId(2, "input-insertion");  // includes remembered settings to protect across Undo
    s.setModifierPassSetting(2, "brakeEnabled", "true"); // steering plus brake
    s.setWindowChain(QStringLiteral("pass:2"), QStringLiteral("orange"), true);
    s.setModifierPassSetting(3, "steerEnabled", "false");
    s.setModifierPassSetting(3, "brakeEnabled", "1"); // brake only
    s.setModifierPassSetting(5, "toggleBrake", "false");
    s.setModifierPassSetting(7, "brakeEnabled", "true");
    s.setModifierPassEnabled(7, false);
    s.setModifierPassSetting(8, "brakeEnabled", "true");
    s.setModifierPassSetting(8, "brakeMaxCount", "0"); // checked, but can never draw a brake mutation
    s.setModifierPassSetting(9, "minCount", "0");
    s.setModifierPassSetting(9, "maxCount", "0");
    const auto rows = s.modifierPasses();
    Check(rows.size() == 10 && rows.at(2).toMap().contains("remembered") &&
          rows.at(2).toMap().contains("chain"), "pass fixture incomplete");
    return rows;
}

QVariantList WithBrakeOff(QVariantList before) {
    for (int index : {2, 3, 4}) {
        auto row = before.at(index).toMap();
        row.insert(QStringLiteral("enabled"), false);
        before[index] = row;
    }
    return before;
}

// Interface Change 4: one speech request carries the recognizer's readings and the module's answer is
// the whole decision; the app binds when asked and does what the answer says.
void TestSpokenFinal() {
    using namespace forevertas;
    using namespace forevertas::app;
    Fixture fixture;
    LocalControl control(fixture.tabs(), [] { return true; });
    const auto rows = [](const QStringList &texts) {
        QVariantList out; double score = -1.;
        for (const auto &t : texts) out << QVariantMap{{"text", t}, {"score", score -= .5}};
        return out;
    };
    QJsonObject seen;
    SetVoiceRequestObserver([&](const QJsonObject &request, const QJsonObject &) { seen = request; });
    const QString read = QStringLiteral("show strategy settings");
    // The module's own decisions (the in-app copy of its code): readings that agree run a native final.
    auto value = control.speakFinal(control.begin(), read, rows({read, QStringLiteral("show the strategy settings")}), -1, true, false, false);
    Check(Status(value) == "ok" && value.value("command") == "search.strategy_settings",
          "a native final whose readings agree did not run");
    const auto sent = seen.value("alternatives").toArray();
    Check(seen.value("mode") == "speech" && seen.value("final").toBool() && seen.value("native_final").toBool() &&
          sent.size() == 2 && sent.at(0).toObject().value("text") == read && sent.at(1).toObject().value("logprob").toDouble() == -2.,
          "the spoken final did not carry its readings");
    value = control.speakFinal(control.begin(), QStringLiteral("play"), rows({QStringLiteral("play"), QStringLiteral("pause")}), -1, true, false, false);
    Check((Status(value) == "disagree" || (Status(value) == "choices" && value.value("choices").toList().size() == 2)) &&
          !fixture.viewer().playing(), "readings naming two commands ran one");
    control.cancel();
    SetVoiceRequestObserver({});

    // What the app does with each kind of answer (a scripted module).
    QString problem;
    const auto intent = ParseLocalIntent(read, problem);
    Check(intent.has_value(), "fixture command did not parse");
    LocalVoiceInput typedInput;
    typedInput.text = read;
    QJsonObject typed = LocalVoiceRequestFields(typedInput);
    typed.insert("interface", 1); typed.insert("id", "t"); typed.insert("final", true);
    const QJsonObject program = AnswerLocalVoiceRequest(typed);
    Check(program.value("kind") == "program", "fixture program answer missing");
    int rounds = 0;
    QJsonObject scripted;
    SetVoiceUnderstanding([&](const QJsonObject &request) {
        ++rounds;
        if (scripted.value("kind") == "bind-then-run") {
            const auto bindings = request.value("bindings").toArray();
            if (bindings.isEmpty()) return QJsonObject{{"kind", "bind"}, {"intents", QJsonArray{EncodeLocalIntent(*intent)}}};
            QJsonObject out = program;
            if (bindings.size() != 1 || bindings.at(0).toObject().value("intent").toObject() != EncodeLocalIntent(*intent) ||
                !bindings.at(0).toObject().contains("bound"))
                out = QJsonObject{{"kind", "refuse"}, {"reason", "the binding did not come back"}};
            out.insert("text", "show the strategy settings");
            return out;
        }
        if (scripted.value("kind") == "bind-forever")
            return QJsonObject{{"kind", "bind"}, {"intents", QJsonArray{EncodeLocalIntent(*intent)}}};
        return scripted;
    });
    auto say = [&](const QJsonObject &answer) {
        scripted = answer; rounds = 0;
        return control.speakFinal(control.begin(), read, rows({read}), -1, true, false, false);
    };
    value = say({{"kind", "bind-then-run"}});
    Check(Status(value) == "ok" && rounds == 2 && value.value("text") == "show the strategy settings",
          "a bind round did not bind, run, and show the chosen reading");
    value = say({{"kind", "refuse"}, {"status_hint", "disagree"}, {"reason", "I heard that more than one way."}});
    Check(Status(value) == "disagree" && value.value("message") == "I heard that more than one way.", "a disagreement was not reported");
    control.cancel();
    value = say({{"kind", "none"}, {"status_hint", "proposal"}, {"reason", "Check it."}});
    Check(Status(value) == "proposal", "a proposal was not a proposal");
    control.cancel();
    value = say({{"kind", "refuse"}, {"status_hint", "invalid"}, {"reason", "I didn't understand that as a command."}});
    Check(Status(value) == "invalid" && value.value("message") == "I didn't understand that as a command.", "heard-but-no-command lost its reason");
    control.cancel();
    QJsonObject uncertain = program; uncertain.insert("uncertain", true); uncertain.insert("reason", "Apply?");
    value = say(uncertain);
    // The one-option card when the reading binds to the shown run, else a proposal: never run.
    Check((Status(value) == "proposal" || (Status(value) == "choices" && value.value("choices").toList().size() == 1)) &&
          !value.contains("command"), "an uncertain program ran");
    control.cancel();
    value = say({{"kind", "bind-forever"}});
    Check(Status(value) == "blocked" && rounds == 5, "a module that never settles was not stopped after 4 bind rounds");
    UseReferenceVoiceUnderstanding();
    // No question open: no pending choice in the context.
    QJsonObject plainContext{{"unset", true}};
    SetVoiceRequestObserver([&](const QJsonObject &request, const QJsonObject &) { plainContext = request.value("context").toObject(); });
    control.submit(control.begin(), read);
    SetVoiceRequestObserver({});
    Check(!plainContext.contains("pending_choice") && !plainContext.contains("unset"), "a request without an open choice claimed one");
    // Text with the frame matcher's own slot marker ("#2") never crashes the decision code.
    for (const QString &mode : {QStringLiteral("typed"), QStringLiteral("speech")}) {
        const QJsonObject hash{{"interface", 1}, {"id", "h"}, {"context_revision", 1}, {"final", true}, {"mode", mode},
                               {"transcript", "Go to tab #2."}, {"native_final", true}, {"context", QJsonObject{}},
                               {"alternatives", QJsonArray{QJsonObject{{"text", "Go to tab #2."}, {"logprob", -1.}},
                                                           QJsonObject{{"text", "Go to tab #12, #3"}, {"logprob", -2.}}}}};
        Check(!AnswerLocalVoiceRequest(hash).value("kind").toString().isEmpty(), "text with #2 got no answer");
    }
    std::cout << "SPOKEN FINAL: readings sent, agreement runs, two commands -> card, bind round, text, disagree, proposal, invalid, one-option card, unsettled module PASS\n";
}

template<class Predicate>
bool Until(Predicate predicate, int limitMs = 30000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < limitMs) QTest::qWait(5);
    return predicate();
}

// No voice module passed its checks (or the one given is damaged): voice control is off and says so;
// the in-app reference never answers in its place.
// A module file as the version store hands it to the loader: with the SHA-256 of the bytes that were checked.
VoiceModuleFile ModuleFile(const QString &path) {
    QFile f(path);
    Check(f.open(QIODevice::ReadOnly), "no test module");
    return {path, QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex())};
}

void TestVoiceOff() {
    using namespace forevertas;
    using namespace forevertas::app;
    Fixture fixture;
    LocalControl control(fixture.tabs(), [] { return true; });
    const QString read = QStringLiteral("show strategy settings");
    QTemporaryDir dir;
    QFile good(QStringLiteral(FOREVERTAS_TEST_DATA_DIR "/voice_wasm/app_good.wasm"));
    Check(dir.isValid() && good.open(QIODevice::ReadOnly), "no test module");
    const QByteArray bytes = good.readAll();
    const QString damaged = dir.filePath(QStringLiteral("forevertas-voice.wasm"));
    QFile out(damaged);
    Check(out.open(QIODevice::WriteOnly) && out.write(bytes.left(bytes.size() / 2)) == bytes.size() / 2, "cannot write damaged module");
    out.close();
    const QString off = QStringLiteral("Voice control is off: the voice module that comes with ForeverTAS failed its checks. "
                                       "Reinstall ForeverTAS or pick another voice version. Nothing changed.");
    using Files = QList<VoiceModuleFile>;
    // (the last one is a good module whose bytes are not the ones that passed the checks)
    for (const Files &chain : {Files{}, Files{ModuleFile(damaged)},
                               Files{ModuleFile(QStringLiteral(FOREVERTAS_TEST_DATA_DIR "/voice_wasm/init_refuses.wasm"))},
                               Files{{good.fileName(), QString(64, u'0')}}}) {
        InstallVoiceModuleChain(chain, QStringLiteral("0.5.0"));
        const auto typed = control.submit(control.begin(), read);
        Check(Status(typed) == "blocked" && typed.value("message") == off, "voice without a module did not say it is off");
        const auto spoken = control.speakFinal(control.begin(), read, {QVariantMap{{"text", read}, {"score", -1.}}}, -1, true, false, false);
        Check(Status(spoken) == "blocked" && spoken.value("message") == off, "a spoken final without a module did not say voice is off");
        Check(AskVoiceUnderstanding(QJsonObject{{"mode", "typed"}, {"transcript", read}}, true).isEmpty(),
              "the in-app reference answered with voice off");
        control.cancel();
    }
#ifdef Q_OS_UNIX
    // Another version is loaded while commands are given: what answered before answers at once until it is ready.
    // The loader is held on its first file, a named pipe nobody has opened for writing yet.
    const QString pipe = dir.filePath(QStringLiteral("held.wasm"));
    Check(::mkfifo(QFile::encodeName(pipe).constData(), 0600) == 0, "cannot make a pipe");
    const auto letGo = [&] { QFile f(pipe); Check(f.open(QIODevice::WriteOnly), "cannot release the loader"); };
    const auto version = [&] {
        AskVoiceUnderstanding(QJsonObject{{"mode", "typed"}, {"transcript", "app play"}}, true);
        return AnsweredVoiceVersion();
    };
    const auto answers = [](const char *name) {
        return [name](const QJsonObject &) { return QJsonObject{{"kind", "refuse"}, {"reason", name}}; };
    };
    const auto reason = [&] {
        return AskVoiceUnderstanding(QJsonObject{{"mode", "typed"}, {"transcript", read}}, true).value("reason").toString();
    };
    SetVoiceUnderstanding(answers("before"));
    std::atomic<int> ready{0};
    const Files next{{pipe, QString(64, u'0')}, ModuleFile(good.fileName())};
    InstallVoiceModuleChain(next, QStringLiteral("0.5.0"), [&](bool usable) { ready = usable ? 1 : -1; });
    std::atomic<bool> answered{false};
    std::thread rescue([&] {  // a request that waits for the loader would never come back
        for (int i = 0; i < 300 && !answered; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!answered) { QFile f(pipe); (void)f.open(QIODevice::WriteOnly); }
    });
    const QString during = reason();
    const bool held = ready == 0;
    answered = true;
    rescue.join();
    Check(during == "before" && held, "a command waited for the modules of another version to load");
    letGo();
    Check(Until([&] { return ready != 0; }, 20000) && ready == 1, "the other version did not load");
    Check(!version().isEmpty(), "the loaded version does not answer");
    // What is installed later wins over a load that ends after it.
    ready = 0;
    InstallVoiceModuleChain(next, QStringLiteral("0.5.0"), [&](bool usable) { ready = usable ? 1 : -1; });
    SetVoiceUnderstanding(answers("later"));
    letGo();
    Check(Until([&] { return ready != 0; }, 20000), "the replaced load did not end");
    Check(reason() == "later", "an older load replaced what was installed after it");
#endif
    // A request that is too much for the module (out of its limit, or more steps than one request may have): refused with
    // the reason, and the module stays in use.
    std::atomic<int> loaded{0};
    SetVoiceUnderstanding({});
    InstallVoiceModuleChain({ModuleFile(QStringLiteral(FOREVERTAS_TEST_DATA_DIR "/voice_wasm/app_many_steps.wasm"))},
                            QStringLiteral("0.5.0"), [&](bool usable) { loaded = usable ? 1 : -1; });
    Check(Until([&] { return loaded != 0; }, 20000) && loaded == 1, "the test module did not load");
    const std::pair<QString, QString> tooMuch[] = {
        {QStringLiteral("@loop"), QStringLiteral("That request was too complex. Please say it in shorter steps. Nothing changed.")},
        {QStringLiteral("@many"), QStringLiteral("That was too much at once. Please say it in shorter steps. Nothing changed.")}};
    for (const auto &c : tooMuch) {
        const QVariantList readings{QVariantMap{{"text", c.first}, {"logprob", -1.}}};
        for (const auto &r : {control.submit(control.begin(), c.first), control.submitPresented(control.begin(), c.first),
                              control.submitSpeech(control.begin(), c.first, 1.),
                              control.speakFinal(control.begin(), c.first, readings, -1, true, false, false)})
            Check(Status(r) == "blocked" && r.value("message") == c.second, "a request that is too much was not refused with its reason");
        Check(!UnderstandVoicePrefix(c.first), "a partial that is too much has a prefix");
        const auto card = AskVoiceUnderstanding(QJsonObject{{"mode", "speech"}, {"transcript", c.first}, {"pending", QJsonObject{}}}, true);
        Check(card.value("status_hint") == "unrelated" && card.value("reason").toString() == c.second, "a card's reply that is too much dropped the card");
        AskVoiceUnderstanding(QJsonObject{{"mode", "typed"}, {"transcript", "app play"}}, true);
        Check(!AnsweredVoiceVersion().isEmpty(), "requests that are too much turned voice off");
    }
    UseReferenceVoiceUnderstanding();
    Check(Status(control.submit(control.begin(), read)) == "ok", "tests lost the reference understanding");
    std::cout << "VOICE OFF: no module, damaged module, module refusing to start -> off with its message, no in-app answer PASS\n";
}

// A program with one changing command: applied in the program's one undo step, or not at all.
void TestProgramCommands() {
    using namespace forevertas;
    auto &prefs = AppPreferences::Instance();
    const bool clear = prefs.voiceRunClearCommands(), confirmAll = prefs.voiceConfirmConsequences();
    const auto restore = qScopeGuard([&] {
        prefs.setVoiceRunClearCommands(clear);
        prefs.setVoiceConfirmConsequences(confirmAll);
        UseReferenceVoiceUnderstanding();
    });
    prefs.setVoiceRunClearCommands(true);
    prefs.setVoiceConfirmConsequences(false);
    Fixture fixture;
    auto &search = fixture.controller();
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&fixture.viewer());
    local.bindHistory(&history);
    search.setBaseInputScript(QStringLiteral("0.00 press up\n5.00 rel up\n"));
    search.setConditionScript(QString());
    search.setRandomizeSeedsOnStart(false);
    QCoreApplication::processEvents();
    history.reset();
    QJsonArray steps;
    int asked = 0;
    SetVoiceUnderstanding([&](const QJsonObject &request) {
        ++asked;
        return QJsonObject{{"interface", 1}, {"id", request.value("id")}, {"context_revision", request.value("context_revision")},
                           {"kind", "program"}, {"steps", steps}};
    });
    const auto condition = EncodeLocalProgramStep({QStringLiteral("condition"), QJsonObject{{"expr", "car.velocity.y > 0"}}, {}});
    const auto cmd = [](LocalAction action, int integer = 0, const QString &argument = {}, double rate = 0) {
        LocalIntent intent{action, argument};
        intent.integer = integer;
        intent.rate = rate;
        return QJsonValue(EncodeLocalProgramStep({QStringLiteral("command"), {}, intent}));
    };
    const auto say = [&](const QJsonArray &what) { steps = what; return Send(local, QStringLiteral("a program")); };
    const auto ok = [](const QVariantMap &r, const char *why) {
        Check(Status(r) == "ok", (std::string(why) + ": " + r.value("message").toString().toStdString()).c_str());
    };

    // Setup step + edit: both, in one undo step that voice Undo owns.
    auto count = history.recordedSteps();
    ok(say({condition, cmd(LocalAction::RandomizeSeeds, 1)}), "a condition with one edit was refused");
    Check(search.conditionScript() == "car.velocity.y > 0" && search.randomizeSeedsOnStart(), "the program did not apply both changes");
    Check(history.recordedSteps() == count + 1 && !history.voiceStep(fixture.tabs().current()->id(), true).isEmpty(),
          "the program is not one voice step");
    Check(history.undo() && search.conditionScript().isEmpty() && !search.randomizeSeedsOnStart(), "one Undo did not restore both");
    // With pass flags, whose edit opens a gesture of its own.
    const auto passes = BrakeFixture(search);
    history.reset();
    QString problem;
    const auto brake = ParseLocalIntent(kBrake, problem);
    Check(brake.has_value(), "brake command did not parse");
    count = history.recordedSteps();
    ok(say({condition, EncodeLocalProgramStep({QStringLiteral("command"), {}, *brake})}), "a condition with a pass edit was refused");
    Check(search.modifierPasses() == WithBrakeOff(passes) && history.recordedSteps() == count + 1 && history.gestureDepth() == 0,
          "the pass edit is not part of the program's step");
    const auto edited = [](QVariantList rows) {  // (what Undo does to linked windows: edit_history_tests)
        for (auto &row : rows) {
            auto pass = row.toMap();
            pass.remove(QStringLiteral("chain"));
            pass.remove(QStringLiteral("remembered"));
            row = pass;
        }
        return rows;
    };
    Check(history.undo() && edited(search.modifierPasses()) == edited(passes) && search.conditionScript().isEmpty(),
          "one Undo did not restore the passes and the condition");
    // View + edit, and a view after the base changed.
    ok(say({cmd(LocalAction::Speed, 0, {}, 2), cmd(LocalAction::RandomizeSeeds, 1)}), "a view with one edit was refused");
    Check(fixture.viewer().playbackSpeed() == 2 && search.randomizeSeedsOnStart(), "the view or the edit is missing");
    ok(say({cmd(LocalAction::DeleteInputsAfter, 1000), cmd(LocalAction::Speed, 0, {}, 4)}), "deleting inputs with a view was refused");
    Check(!search.baseInputScript().contains("5.00") && fixture.viewer().playbackSpeed() == 4,
          "the view after a base edit was skipped");
    // A refused change takes the setup steps back.
    history.flush();
    count = history.recordedSteps();
    auto r = say({condition, cmd(LocalAction::PassRemove, 99)});
    Check(Status(r) == "blocked" && r.value("message").toString().endsWith("Nothing changed.") && search.conditionScript().isEmpty(),
          "a refused edit left the program's condition");
    r = say({condition, cmd(LocalAction::Start)});
    Check(Status(r) == "blocked" && search.conditionScript().isEmpty() && !search.running(), "a refused start left the program's condition");
    // What the edit history does not record runs once the step is complete.
    ok(say({condition, cmd(LocalAction::TabRename, 0, QStringLiteral("Sprint"))}), "a condition with a tab name was refused");
    Check(fixture.tabs().current()->name() == "Sprint" && !search.conditionScript().isEmpty() &&
          !history.voiceStep(fixture.tabs().current()->id(), true).isEmpty(), "the tab name or the condition is missing");
    Check(history.undo() && search.conditionScript().isEmpty(), "the condition kept no undo step");
    // The change would act on the wrong tab: views run after it.
    const bool seeds = search.randomizeSeedsOnStart();
    fixture.tabs().newTab();
    fixture.tabs().setCurrentIndex(0);
    r = say({cmd(LocalAction::NextTab), cmd(LocalAction::RandomizeSeeds, seeds ? 0 : 1)});
    Check(Status(r) == "blocked" && fixture.tabs().currentIndex() == 0 && search.randomizeSeedsOnStart() == seeds,
          "a change said about the next tab changed this one");
    // "Review every transcript": the change waits for its card, which then applies it.
    prefs.setVoiceRunClearCommands(false);
    r = say({condition, cmd(LocalAction::RandomizeSeeds, seeds ? 0 : 1)});
    Check(Status(r) == "review" && search.conditionScript().isEmpty() && search.randomizeSeedsOnStart() == seeds,
          "a program with an edit skipped its card");
    // (what cannot run says so at once: no card for it)
    const auto shown = Ticket(r);
    r = say({cmd(LocalAction::Speed, 0, {}, 1), cmd(LocalAction::PassRemove, 99)});
    Check(Status(r) == "blocked" && fixture.viewer().playbackSpeed() == 4, "an impossible change asked for approval");
    Check(Status(local.confirm(shown)) == "stale" && search.conditionScript().isEmpty(), "an old card still applied");
    r = say({condition, cmd(LocalAction::RandomizeSeeds, seeds ? 0 : 1)});
    ok(local.confirm(Ticket(r)), "the approved program was refused");
    Check(!search.conditionScript().isEmpty() && search.randomizeSeedsOnStart() != seeds, "the approved program did not apply");
    prefs.setVoiceRunClearCommands(true);

    // The cue modes are 0, 1 and 2: any other number is no command.
    QSignalSpy ui(&local, &LocalControl::uiAction);
    for (const int mode : {-1, 3, 7, 1 << 30}) {
        r = say({cmd(LocalAction::CueMode, mode)});
        Check(Status(r) != "ok" && Status(r) != "accepted" && ui.isEmpty(), "a cue mode that does not exist ran");
        r = say({cmd(LocalAction::CueMode, mode), cmd(LocalAction::Speed, 0, {}, 1)});
        Check(Status(r) != "ok" && ui.isEmpty(), "a cue mode that does not exist ran in a program");
    }
    Check(Status(say({cmd(LocalAction::CueMode, 2)})) == "accepted" && ui.size() == 1, "an existing cue mode was refused");

    // Too long for a command: refused before the module is asked, every time.
    asked = 0;
    const QString longest(kMaxVoiceText, u'a');
    for (const QString &pasted : {longest + u'a', QString(4000, u'a'), QString(300 * 1024, u'a')}) {
        const auto tooLong = [&](const QVariantMap &answer) {
            return Status(answer) == "blocked" && answer.value("message") == "Command too long (at most 750 characters). Nothing ran.";
        };
        Check(tooLong(Send(local, pasted)), "a pasted text was not refused as too long");
        Check(tooLong(local.submitPresented(local.begin(), pasted)), "a pasted text was not refused as too long in the window");
        Check(tooLong(local.speakFinal(local.begin(), pasted, {}, -1, true, true, false)), "a heard text over the limit was not refused");
        Check(tooLong(local.speakFinal(local.begin(), "a", {QVariantMap{{"text", pasted}, {"logprob", -1.}}}, -1, true, true, false)),
              "a reading over the limit was not refused");
        Check(!UnderstandVoicePrefix(pasted), "a partial over the limit has a prefix");
    }
    Check(asked == 0, "a text over the limit reached the voice module");
    // The module takes whole search plans of more than 256 characters: up to the limit it is asked.
    Send(local, longest);
    Check(asked == 1, "a text of the longest allowed length did not reach the voice module");
    std::cout << "PROGRAM COMMANDS: one edit, pass flags, view, refusal, tab, order, card, cue range, length PASS\n";
}

void TestPassCommands() {
    using namespace forevertas;
    for (const auto &registration : ModifierRegistry()) {
        for (auto channel : {ModifierChannel::Brake, ModifierChannel::Gas, ModifierChannel::Steering,
                             ModifierChannel::Accelerate}) {
            Check(registration.accesses(registration.defaultSettings, channel, ModifierAccess::Writes).has_value(),
                  "unclassified modifier in registry");
        }
    }
    // Read-only metadata must never be treated as a write, and a future
    // modifier with no declaration must not quietly be classified as safe.
    auto readOnly = ModifierRegistry().front();
    readOnly.accessRules = {{ModifierChannel::Brake, nullptr, nullptr, nullptr, true, false}};
    Check(readOnly.accesses({}, ModifierChannel::Brake, ModifierAccess::Reads) == true &&
          readOnly.accesses({}, ModifierChannel::Brake, ModifierAccess::Writes) == false, "read-only class");
    readOnly.accessRules.clear();
    Check(!readOnly.accesses({}, ModifierChannel::Brake, ModifierAccess::Writes), "missing capability metadata");
    Fixture fixture;
    auto &s = fixture.controller();
    LocalControl local(fixture.tabs());
    auto *store = fixture.tabs().current()->setup();
    EditHistory history;
    history.setController(&s);
    history.setViewer(&fixture.viewer());
    QCoreApplication::processEvents();
    const auto unchanged = Send(local, kBrake);
    Check(Status(unchanged) == "ok" && unchanged.value("data").toMap().value("matched").toInt() == 0,
          "no brake writers");
    const auto before = BrakeFixture(s);
    const auto after = WithBrakeOff(before);
    Check(Status(Send(local, kBrake)) == "blocked" && s.modifierPasses() == before,
          "allowing a mutation without the window Undo context");
    local.bindHistory(&history);
    history.reset();
    QSignalSpy passSignals(&s, &SearchController::modifierPassesChanged);
    QSignalSpy saves(store, &SetupStore::changed);
    const auto read = Send(local, QStringLiteral("which passes write brake inputs?"));
    Check(Status(read) == "ok" && read.value("data").toMap().value("matched").toInt() == 4 &&
          passSignals.isEmpty() && saves.isEmpty(), "query did not include exactly the brake writers");
    const auto ticket = local.begin();
    const auto changed = local.submit(ticket, kBrake);
    const auto data = changed.value("data").toMap();
    Check(Status(changed) == "ok" && data.value("matched").toInt() == 4 &&
          data.value("changed").toInt() == 3 && data.value("already").toInt() == 1 &&
          s.modifierPasses() == after, "did not disable only enabled brake writers");
    Check(passSignals.count() == 1 && saves.count() == 1, "batch was not one update");
    Check(Status(local.submit(ticket, kBrake)) == "stale", "a consumed command was reused");
    const auto repeat = Send(local, kBrake).value("data").toMap();
    Check(repeat.value("changed").toInt() == 0 && repeat.value("already").toInt() == 4 &&
          passSignals.count() == 1 && saves.count() == 1, "already-off batch produced a write");
    Check(history.undo() && s.modifierPasses() == before, "Undo lost pass metadata");
    Check(!history.canUndo(), "Undo split the edit");
    Check(passSignals.count() == 2, "Undo emitted several pass changes");
    Check(saves.count() == 2, "Undo changed unrelated settings");
    Check(history.redo() && s.modifierPasses() == after && history.undo(), "batch Redo lost state");
    const auto stale = local.begin();
    s.setModifierPassSetting(2, "brakeEnabled", "false");
    s.setModifierPassSetting(2, "brakeEnabled", "true");
    Check(Status(local.submitSpeech(stale, kBrake, 1.0)) == "stale" && s.modifierPasses() == before,
          "stale speech after edit and revert");
    s.setModifierPassSetting(7, "brakeEnabled", "uncertain");
    const auto invalid = s.modifierPasses();
    Check(Status(Send(local, kBrake)) == "blocked" && s.modifierPasses() == invalid,
          "ambiguous flag allowed partial execution");
    s.setModifierPassSetting(7, "brakeEnabled", "true");
    s.setModifierPassSetting(8, "brakeMaxCount", "-1");
    Check(Status(Send(local, kBrake)) == "blocked", "invalid count allowed");
    s.setModifierPassSetting(8, "brakeMaxCount", "0");
    Check(Status(local.submitSpeech(local.begin(), kBrake, .5)) == "proposal" &&
          Status(local.submitSpeech(local.begin(), kBrake, std::numeric_limits<double>::quiet_NaN())) == "proposal" &&
          s.modifierPasses() == before, "low-confidence speech executed");
    Check(Status(local.submitSpeech(local.begin(), kBrake + QStringLiteral(" except the first"), 1)) == "clarify" &&
          s.modifierPasses() == before, "ambiguous exception used a legacy broad pass action");
    for (const QString &bad : {QStringLiteral("do not ") + kBrake,
                               QStringLiteral("disable passes that modify brake inputs"),
                               QStringLiteral("disable all passes that may affect the car")}) {
        // Heard but no command: a proposal, or (module 0.5.0-preview.5) "not a command" with the closest one.
        const auto refused = Status(local.submitSpeech(local.begin(), bad, 1));
        local.cancel();
        Check((refused == "proposal" || refused == "invalid") &&
              s.modifierPasses() == before, "negative, partial or ambiguous command executed");
    }
    history.beginGesture();
    Check(Status(Send(local, kBrake)) == "blocked", "nested gesture");
    history.endGesture();
    history.reset();
    Check(Status(local.submitSpeech(local.begin(), kBrake, 1)) == "ok" &&
          s.modifierPasses() == after, "final speech did not execute");
    const auto enable = Send(local, QStringLiteral("enable all passes that modify brake inputs"));
    Check(enable.value("data").toMap().value("changed").toInt() == 4 && history.undo() &&
          s.modifierPasses() == after && history.undo() && s.modifierPasses() == before,
          "adjacent gestures merged");
    const auto gas = Send(local, QStringLiteral("turn off all passes that write gas inputs"));
    Check(gas.value("data").toMap().value("changed").toInt() == 3 &&
          history.undo() && s.modifierPasses() == before, "analog gas channel predicate");
    const auto acceleration = Send(local, QStringLiteral("list passes that modify acceleration inputs"));
    Check(acceleration.value("data").toMap().value("matched").toInt() == 3, "acceleration predicate");
    const auto steering = Send(local, QStringLiteral("show passes that read steering inputs"));
    Check(steering.value("data").toMap().value("matched").toInt() == 8, "steering predicate");
    const auto undo = QStringLiteral("undo last pass edit");
    Check(Status(Send(local, kBrake)) == "ok" && local.canUndoPassEdit() &&
          Status(Send(local, undo)) == "ok" && !local.canUndoPassEdit() && s.modifierPasses() == before,
          "command-scoped Undo");
    Check(Status(Send(local, kBrake)) == "ok", "second undoable command");
    s.setModifierPassSetting(1, "accelerateEnabled", "false");
    Check(!local.canUndoPassEdit() && Status(Send(local, undo)) == "blocked" &&
          s.modifierPasses().at(1).toMap().value("settings").toMap().value("accelerateEnabled") == "false",
          "command Undo overrode manual work");
    s.setModifierPassSetting(1, "accelerateEnabled", "true");
    history.reset();
    BrakeFixture(s);
    const auto prior = local.begin();
    fixture.tabs().newTab();
    Check(Status(local.submitSpeech(prior, kBrake, 1)) == "stale" && s.modifierPasses() == before,
          "new tab did not supersede speech");
}

void TestGuidedPasses() {
    Fixture fixture;
    auto &search = fixture.controller();
    LocalControl backend(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&fixture.viewer());
    QCoreApplication::processEvents();
    backend.bindHistory(&history);
    const auto before = BrakeFixture(search);
    history.reset();
    QSignalSpy writes(&search, &SearchController::modifierPassesChanged);
    auto stage = [&] { return backend.stageSpeech(backend.begin(), kBrake, 1); };
    auto prepared = stage();
    const auto key = Ticket(prepared);
    Check(Status(prepared) == "prepared" && !key.isEmpty() && writes.isEmpty() &&
          search.modifierPasses() == before && !history.canUndo(), "guided planning changed the tab");
    Check(Status(backend.submit(key, kBrake)) == "stale" && Status(backend.confirm(key)) == "stale",
          "wrong API accepted a prepared transaction");
    Check(Status(backend.finishGuided(key)) == "stale" && writes.isEmpty(),
          "a first-arrival callback committed before visiting every row");
    prepared = stage();
    const auto visitedKey = Ticket(prepared);
    Check(Status(backend.visitGuidedPass(visitedKey, 4, "input-deletion")) == "stale",
          "out of order step reached a plan");
    for (const auto &match : prepared.value("data").toMap().value("passes").toList()) {
        const auto row = match.toMap();
        if (row.value("enabled_before") == row.value("enabled_after")) continue;
        Check(Status(backend.visitGuidedPass(visitedKey, row.value("number").toInt(),
                                            row.value("id").toString())) == "staged" &&
              writes.isEmpty() && search.modifierPasses() == before,
              "provisional step saved the setup");
    }
    const auto commit = backend.finishGuided(visitedKey);
    Check(Status(commit) == "ok" && writes.size() == 1 && search.modifierPasses() == WithBrakeOff(before) &&
          backend.canUndoPassEdit(), "guided arrival did not atomically commit");
    Check(Status(backend.finishGuided(visitedKey)) == "stale" && writes.size() == 1, "duplicate arrival changed the tab");
    Check(Status(stage()) == "ok" && writes.size() == 1, "no-op was staged");
    Check(Status(Send(backend, QStringLiteral("undo last pass edit"))) == "ok" &&
          search.modifierPasses() == before, "guided undo was not one scoped gesture");
    // A change applied after the guided visit is a voice edit like one applied at once: plain spoken "undo" takes it back.
    {
        const auto again = stage();
        const auto againKey = Ticket(again);
        for (const auto &match : again.value("data").toMap().value("passes").toList()) {
            const auto row = match.toMap();
            if (row.value("enabled_before") == row.value("enabled_after")) continue;
            backend.visitGuidedPass(againKey, row.value("number").toInt(), row.value("id").toString());
        }
        Check(Status(backend.finishGuided(againKey)) == "ok" && search.modifierPasses() == WithBrakeOff(before),
              "second guided change did not apply");
        const auto spokenUndo = backend.submitSpeech(backend.begin(), QStringLiteral("undo"), 1.);
        Check(Status(spokenUndo) == "ok" && search.modifierPasses() == before,
              "spoken undo refused a change applied after the guided visit");
        if (Status(spokenUndo) != "ok") std::cerr << spokenUndo.value("message").toString().toStdString() << "\n";
    }
    const auto mutate = Ticket(stage());
    search.setModifierPassSetting(2, "brakeEnabled", "false");
    search.setModifierPassSetting(2, "brakeEnabled", "true");
    const auto count = writes.count();
    Check(Status(backend.finishGuided(mutate)) == "stale" && writes.count() == count &&
          search.modifierPasses() == before, "setup ABA let staged action overwrite manual work");
    const auto cancelled = Ticket(stage());
    backend.cancel();
    Check(Status(backend.finishGuided(cancelled)) == "stale" && search.modifierPasses() == before,
          "cancelled staged edit ran");
    const auto sensitive = backend.stageSpeech(backend.begin(), QStringLiteral("horizon 12s"), 1);
    Check(Status(sensitive) == "review" && Status(backend.finishGuided(Ticket(sensitive))) == "stale",
          "guided arrival bypassed review");
    const auto negated = Status(backend.stageSpeech(backend.begin(), QStringLiteral("do not ") + kBrake, 1));
    backend.cancel();
    Check((negated == "proposal" || negated == "invalid") && search.modifierPasses() == before, "negation got staged");
    const auto switched = Ticket(stage());
    fixture.tabs().newTab();
    Check(Status(backend.finishGuided(switched)) == "stale" && search.modifierPasses() == before,
          "guided edit survived tab switch");
}

void TestPassSubsetAction() {
    Fixture fixture;
    auto &search=fixture.controller();
    LocalControl backend(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&fixture.viewer());
    QCoreApplication::processEvents();
    backend.bindHistory(&history);
    const auto before=BrakeFixture(search);
    const auto after=WithBrakeExceptFirstOff(before);
    history.reset();
    QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
    const auto undoText=QStringLiteral("undo last pass edit");
    const auto beforeSetup=fixture.tabs().current()->setup()->values();
    const auto revBefore=fixture.tabs().current()->setup()->revision();

    const QString ambiguous=QStringLiteral("disable brake writing passes except the first one");
    auto reply=Send(backend,ambiguous);
    Check(Status(reply)=="clarify" && reply.value("message").toString().contains("first row") &&
          !reply.contains("ticket"),"ambiguous typed ordinal hid scope or returned a write ticket");
    Check(Status(backend.stageSpeech(backend.begin(),ambiguous,1))=="clarify",
          "ambiguous spoken clause was widened or silently blocked");
    for (const auto &bad:{QStringLiteral("do not ")+kBrakeSubset,
                          kBrakeSubset+QStringLiteral(" actually cancel"),
                          QStringLiteral("disable brake writing passes except the first enabled one"),
                          QStringLiteral("disable brake-writing passes except the second matching one"),
                          QStringLiteral("disable gas-writing passes except the first matching one"),
                          QStringLiteral("disable brake-reading passes except the first matching one")}) {
        Check(Status(Send(backend,bad))=="invalid" &&
              [&]{const auto r=Status(backend.stageSpeech(backend.begin(),bad,1));backend.cancel();return r=="proposal"||r=="invalid";}(),
              "unsupported scope broadened");
    }
    Check(Status(Send(backend,QStringLiteral("disable all passes that write brake inputs except the first in the Passes list")))=="blocked",
          "non-writer setup row exclusion was silently ignored");
    Check(Status(backend.stageSpeech(backend.begin(),kBrakeSubsetSpoken,.90))=="proposal" && writes.isEmpty(),
          "fail-closed input or confidence wrote real flags");

    const auto typed=Send(backend,kBrakeSubset);
    const auto counts=typed.value("data").toMap();
    Check(Status(typed)=="ok" && counts.value("changed").toInt()==2 && counts.value("excluded").toInt()==1 &&
          search.modifierPasses()==after && writes.size()==1 && history.canUndo() &&
          fixture.tabs().current()->setup()->revision()==revBefore+1,
          "typed subset didn't commit two relevant flags, keep first, or write once");
    Check(Status(Send(backend,kBrakeSubset))=="ok" && writes.size()==1 && search.modifierPasses()==after,
          "idempotent subset wrote again");
    Check(Status(Send(backend,undoText))=="ok" && search.modifierPasses()==before && !history.canUndo() &&
          fixture.tabs().current()->setup()->values()==beforeSetup,
          "typed subset Undo didn't restore the exact original native values in one step");

    auto begin=[&] { return backend.stageSpeech(backend.begin(),kBrakeSubsetSpoken,1); };
    auto prepare=begin();
    auto key=Ticket(prepare);
    Check(Status(prepare)=="prepared" && !key.isEmpty() && search.modifierPasses()==before &&
          !history.canUndo(),"spoken subset wrote before guidance");
    Check(Status(backend.visitGuidedPass(key,3,"input-insertion"))=="stale",
          "passed visible gate for intentionally preserved first writer");
    Check(Status(backend.visitGuidedPass(key,5,"existing-event-perturbation"))=="stale",
          "later selected writer bypassed guide order");
    Check(Status(backend.finishGuided(key))=="stale" && search.modifierPasses()==before,
          "finish before both admissible rows applied an edit");

    auto visit=[&](const QString &ticket) {
        for (const auto index:{3,4}) {
            const auto row=before.at(index).toMap();
            Check(Status(backend.visitGuidedPass(ticket,index+1,row.value("id").toString()))=="staged" &&
                  search.modifierPasses()==before,"guidance saved one row instead of staging precisely");
        }
    };
    prepare=begin();
    key=Ticket(prepare);
    const auto baseWrites=writes.size();
    visit(key);
    Check(writes.size()==baseWrites && Status(backend.finishGuided(key))=="ok" &&
          writes.size()==baseWrites+1 && search.modifierPasses()==after && backend.canUndoPassEdit(),
          "guided commit did not match typed native one-write outcome");
    Check(Status(backend.finishGuided(key))=="stale" && writes.size()==baseWrites+1,
          "duplicate guide completion wrote again");
    Check(Status(Send(backend,undoText))=="ok" && search.modifierPasses()==before &&
          fixture.tabs().current()->setup()->values()==beforeSetup,"spoken Undo didn't restore exact original setup");

    key=Ticket(begin());
    visit(key);
    backend.cancel();
    Check(Status(backend.finishGuided(key))=="stale" && search.modifierPasses()==before,
          "cancel after visual visits applied flags");
    key=Ticket(begin());
    visit(key);
    search.setModifierPassSetting(3,"brakeEnabled","false");
    search.setModifierPassSetting(3,"brakeEnabled","1");
    const auto manualWrites=writes.size();
    Check(Status(backend.finishGuided(key))=="stale" && search.modifierPasses()==before &&
          writes.size()==manualWrites,"setup mutation and revert retargeted the staged selector");
    history.reset();
    key=Ticket(begin());
    visit(key);
    fixture.tabs().newTab();
    Check(Status(backend.finishGuided(key))=="stale" && search.modifierPasses()==before,
          "tab switch applied a prepared subset");

    // A configured but disabled first writer is still the first matching row,
    // not the first enabled one; it must not be re-enabled by this action.
    Fixture disabledFirst;
    auto &s2=disabledFirst.controller();
    BrakeFixture(s2);
    s2.setModifierPassEnabled(2,false);
    const auto start=s2.modifierPasses();
    LocalControl other(disabledFirst.tabs());
    EditHistory h2;
    h2.setController(&s2);
    h2.setViewer(&disabledFirst.viewer());
    QCoreApplication::processEvents();
    h2.reset();
    other.bindHistory(&h2);
    Check(Status(Send(other,kBrakeSubset))=="ok" && s2.modifierPasses()==WithBrakeExceptFirstOff(start),
          "disabled first writer was enabled or later writer wrongly exempted");
}

void TestControllers() {
    Fixture fixture;
    auto &tabs = fixture.tabs();
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    bool locked = false;
    LocalControl control(tabs, [&] { return locked; });
    const auto help = Send(control, QStringLiteral("explain adaptive escalation"));
    Check(Status(help) == "ok" && help.value("data").toMap().value("place").toString() == "searching#escalation",
          "offline feature help");
    Check(Status(Send(control, QStringLiteral("how do I find video export"))) != "invalid", "manual query parser");
    // An unknown topic: refused by the parser (invalid) or by the help (blocked).
    const auto invented = Status(Send(control, QStringLiteral("help blarglenotafeature")));
    Check(invented == "blocked" || invented == "invalid", "invented help answer");
    const auto status = Send(control, QStringLiteral("status"));
    Check(Status(status) == QStringLiteral("ok") &&
          status.value(QStringLiteral("data")).toMap().value(QStringLiteral("tab")).toString() == tabs.current()->id(),
          "status reads actual active tab");
    Check(Status(Send(control, QStringLiteral("play"))) == QStringLiteral("blocked"), "play without a run");
    Check(Status(Send(control, QStringLiteral("stop search"))) == QStringLiteral("blocked"), "stop without search");
    Check(Status(Send(control, QStringLiteral("start search"))) == QStringLiteral("blocked"),
          "starting a search without a loaded map");
    Check(Status(Send(control, QStringLiteral("search status"))) == QStringLiteral("ok"), "query search");
    const QString smallScript = QStringLiteral("0.00 press up\n");
    search.setBaseInputScript(smallScript);
    const int baseRevision = tabs.current()->tas()->baseRevision();
    for (int i = 0; i != 500; ++i) {
        const auto candidates = control.suggest(QStringLiteral("press left at 1.20"));
        (void)candidates;
    }
    Check(tabs.current()->tas()->baseRevision() == baseRevision && search.baseInputScript() == smallScript,
          "partial transcript changed the base");
    const QString abandoned = control.begin();
    const QString latest = control.begin();
    Check(Status(control.submit(abandoned, QStringLiteral("faster"))) == QStringLiteral("stale"),
          "superseded command won");
    Check(Status(control.submit(latest, QStringLiteral("faster"))) == QStringLiteral("ok") &&
          viewer.playbackSpeed() == 2.0, "view request");
    Check(Status(control.submit(latest, QStringLiteral("faster"))) == QStringLiteral("stale") &&
          viewer.playbackSpeed() == 2.0, "retry changed speed twice");
    Check(Status(Send(control, QStringLiteral("speed half"))) == QStringLiteral("ok") &&
          viewer.playbackSpeed() == 0.5, "spoken speed");
    const auto cancelled = Send(control, QStringLiteral("press left at 1.20"));
    Check(Status(cancelled) == QStringLiteral("review") && search.baseInputScript() == smallScript,
          "edit was not staged");
    control.cancel();
    Check(Status(control.confirm(Ticket(cancelled))) == QStringLiteral("stale") &&
          search.baseInputScript() == smallScript, "cancelled edit committed");
    const auto review = Send(control, QStringLiteral("add input 1.20-1.40 press left"));
    Check(Status(control.submit(Ticket(review), QStringLiteral("yes"))) == QStringLiteral("stale"),
          "text inadvertently approved an edit");
    Check(Status(control.confirm(Ticket(review))) == QStringLiteral("ok") &&
          search.baseInputScript() == smallScript + QStringLiteral("1.20-1.40 press left\n") &&
          search.baseInputScriptError().isEmpty(), "valid range not committed");
    const int revised = tabs.current()->tas()->baseRevision();
    Check(revised == baseRevision + 1 && Status(control.confirm(Ticket(review))) == QStringLiteral("stale") &&
          revised == tabs.current()->tas()->baseRevision(), "duplicate confirmation");
    Check(Status(Send(control, QStringLiteral("press left at 1.40"))) == QStringLiteral("blocked"),
          "would overwrite the release at the end of the range");
    Check(search.undoBaseInputScript() && search.baseInputScript() == smallScript, "existing undo lost");
    const auto beforeChange = Send(control, QStringLiteral("press right at 1.20"));
    search.setBaseInputScript(QStringLiteral("0.30 press up"));
    Check(Status(control.confirm(Ticket(beforeChange))) == QStringLiteral("stale") &&
          search.baseInputScript() == QStringLiteral("0.30 press up"), "lost human edit");
    const auto beforeSetup = Send(control, QStringLiteral("horizon 12s"));
    search.setSimulationHorizonMs(QStringLiteral("5000"));
    Check(Status(control.confirm(Ticket(beforeSetup))) == QStringLiteral("stale") &&
          search.simulationHorizonMs() == QStringLiteral("5000"), "stale setup");
    const auto horizon = Send(control, QStringLiteral("horizon 12s"));
    Check(Status(control.confirm(Ticket(horizon))) == QStringLiteral("ok") &&
          search.simulationHorizonMs() == QStringLiteral("12000"), "search end edit");
    const auto beforeTab = Send(control, QStringLiteral("horizon 3s"));
    tabs.newTab();
    Check(tabs.count() == 2 && Status(control.confirm(Ticket(beforeTab))) == QStringLiteral("stale"),
          "tab switch did not revoke approval");
    Check(Status(Send(control, QStringLiteral("switch to tab one"))) == QStringLiteral("ok")
          && tabs.currentIndex() == 0, "tab navigation");
    const QString old = control.begin();
    tabs.nextTab();
    tabs.previousTab();
    Check(Status(control.submit(old, QStringLiteral("speed 5"))) == QStringLiteral("stale"),
          "tab changed away and back");
    Check(Status(Send(control, QStringLiteral("tab 99"))) == QStringLiteral("blocked"), "invalid destination");
    Check(Status(Send(control, QStringLiteral("list tabs"))) == QStringLiteral("ok"), "list tabs");
    const auto beforeLock = Send(control, QStringLiteral("horizon 10s"));
    locked = true;
    Check(Status(control.confirm(Ticket(beforeLock))) == QStringLiteral("blocked") &&
          Status(Send(control, QStringLiteral("next tab"))) == QStringLiteral("blocked") &&
          Status(Send(control, QStringLiteral("status"))) == QStringLiteral("ok") &&
          tabs.currentIndex() == 0 && search.simulationHorizonMs() == QStringLiteral("12000"),
          "shared or closing window must remain read-only");
    locked = false;
    QString reentry;
    QObject::connect(&viewer, &forevertas::viewer::RaceViewerController::playbackSpeedChanged, &control, [&] {
        reentry = Status(Send(control, QStringLiteral("speed 3")));
    });
    Send(control, QStringLiteral("speed 1"));
    Check(reentry == QStringLiteral("busy") && viewer.playbackSpeed() == 1, "recursive dispatch");
    const auto ticket = control.begin();
    QString crossThread;
    std::thread worker([&] { crossThread = Status(control.submit(ticket, QStringLiteral("faster"))); });
    worker.join();
    Check(crossThread == QStringLiteral("busy") && viewer.playbackSpeed() == 1, "worker touched window state");
    search.setBaseInputScript(QString(65537, u' '));
    Check(Status(Send(control, QStringLiteral("press left at 1.20"))) == QStringLiteral("blocked"),
          "over-budget input edit");
}

template<class Fn, class Prepare>
void Measure(const char *name, int count, Fn operation, Prepare prepare) {
    using namespace std::chrono;
    for (int i = 0; i < 200; ++i) { prepare(i); operation(i); }
    std::vector<qint64> times;
    times.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        prepare(i);
        const auto t0 = steady_clock::now();
        operation(i);
        const auto t1 = steady_clock::now();
        times.push_back(duration_cast<nanoseconds>(t1 - t0).count());
    }
    std::sort(times.begin(), times.end());
    const auto percentile = [&](double p) {
        return times[static_cast<std::size_t>(std::ceil(p * count)) - 1] / 1000.0;
    };
    std::cout << name << " n=" << count << " p50=" << percentile(.5) << " p95=" << percentile(.95)
              << " p99=" << percentile(.99) << " microseconds\n";
}


template<class Fn>
void Measure(const char *name, int count, Fn operation) {
    Measure(name, count, operation, [](int) {});
}


void CheckReplayExtractionKeepsEdits(const QString &packs,const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    Fixture fixture;
    auto &search=fixture.controller();
    search.setReplayPath(replay);
    Check(Until([&]{return search.canExtractReplayInputs();},30000),"expected a readable recorded-input replay");
    const auto previous = QStringLiteral("0.00 press up\n");
    search.setBaseInputScript(previous);
    search.extractReplayInputs();
    Check(search.extractingReplayInputs(),"extractor did not start");
    const auto edited=QStringLiteral("0.00 press up\n0.02 steer 123\n0.40 release up\n");
    search.setBaseInputScript(edited);
    Check(Until([&]{return !search.extractingReplayInputs();},30000),"input extraction did not settle");
    Check(search.baseInputScript()==edited && search.replayInputStatusText().contains("Base inputs changed"),
          "asynchronous replay extraction overwrote a newer Base edit");
    Check(search.undoBaseInputScript() && search.baseInputScript()==previous,
          "discarded extraction touched the Base undo history");
    Check(Until([&]{return search.canExtractReplayInputs();}),"retry action did not re-enable");
    search.extractReplayInputs();
    Check(Until([&]{return !search.extractingReplayInputs();}),"unchanged extraction did not settle");
    Check(!search.baseInputScript().trimmed().isEmpty() && search.baseInputScript()!=previous &&
          search.replayInputStatusText()==QLatin1String("Replay inputs extracted"),
          "unchanged Base did not receive the real replay inputs");
    Check(search.undoBaseInputScript() && search.baseInputScript()==previous,
          "accepted extraction is not undoable");
}

// In the simplified UI the first History page lists searches; a restart
// row becomes selectable only after opening that specific search.
[[maybe_unused]] void OpenHistoryGroup(HistoryModel *history, QObject *panel, const QString &directory) {
    Check(history && panel && Until([&] { return history->historyShown(); }), "History panel is hidden");
    history->reload();
    Check(Until([&] { return !history->loading() && history->searches()->indexOfKey(directory) >= 0; }),
          "saved search is absent on the grouped History page");
    const int position = history->searches()->indexOfKey(directory);
    Check(QMetaObject::invokeMethod(panel, "openSearch", Q_ARG(QVariant, QVariant(position))) &&
          Until([&] { return history->search() == directory && !history->readingRows(); }),
          "the normal History panel failed to open the saved search");
}

// Optional proof from this isolated window only. Read back rendered frames
// in memory first so encoding never stalls the timer being measured.
struct Proof {
    QString path = qEnvironmentVariable("FOREVERTAS_LOCAL_PROOF_DIR");
    struct Frame { qint64 time; double x; double y; bool visible; QImage pixels; };
    std::vector<Frame> frames;
    QElapsedTimer clock;
    bool enabled() const { return !path.isEmpty(); }
    void capture(QQuickWindow *window, QQuickItem *trail) {
        if (!enabled()) return;
        frames.push_back({clock.isValid() ? clock.elapsed() : -1,
            trail->property("tipX").toDouble(), trail->property("tipY").toDouble(),
            trail->property("pointerVisible").toBool(), window->grabWindow()});
    }
    void save() const {
        if (!enabled()) return;
        Check(QDir().mkpath(path), "cannot create proof directory");
        QFile manifest(path + "/frames.tsv");
        Check(manifest.open(QIODevice::WriteOnly), "cannot write proof timestamps");
        QTextStream out(&manifest);
        out << "frame\tms\tx\ty\tarrow\n";
        int i = 0;
        for (const auto &frame : frames) {
            const QString name = QStringLiteral("%1.png").arg(i++, 3, 10, QChar('0'));
            Check(!frame.pixels.isNull() && frame.pixels.save(path + "/" + name), "cannot save window frame");
            out << name << '\t' << frame.time << '\t' << frame.x << '\t' << frame.y << '\t' << frame.visible << '\n';
        }
    }
};

QQuickItem *FindVisual(QQuickItem *parent, const QString &name) {
    if (parent->objectName() == name) return parent;
    for (auto *child : parent->childItems())
        if (auto *result = FindVisual(child, name)) return result;
    return nullptr;
}

using ActTrace = QSignalSpy;
void VerifyPassTrail(const ActTrace &before, const ActTrace &after,
                     const ActTrace &opens, const ActTrace &selections) {
    QStringList sequence;
    int prior = 0;
    for (const auto &act : after) {
        const auto kind = act.at(0).toString();
        if (kind.startsWith(QStringLiteral("panel:"))) continue;
        const int frame = act.at(2).toInt();
        const int row = act.at(1).toInt();
        Check(frame > prior || (frame == prior && kind == "native-commit"), "step outran or skipped a rendered arrival");
        const auto preceding = std::find_if(before.cbegin(), before.cend(), [&](const auto &x) { return x == act; });
        Check(preceding != before.cend(), "no rendered predecessor controls this action");
        prior = frame;
        sequence << kind + QStringLiteral(":%1").arg(row);
    }
    const QStringList expected {
        "open-pass-dropdown:3", "select-pass:3", "stage-pass:3",
        "open-pass-dropdown:4", "select-pass:4", "stage-pass:4",
        "open-pass-dropdown:5", "select-pass:5", "stage-pass:5", "native-commit:0"};
    Check(sequence == expected, "the native sequence did not visibly select each individual pass");
    Check(opens.size() >= 6 && selections.size() >= 3, "the real popup/selector did not open and change");
}

// The process's one QML engine, as in the app. Qt gives the app's singletons (Preferences, DockDefaults...) to the
// first engine that asks for them and null to any other: a window of a second engine has no dock layout. (Qt tells
// engines apart by address, so a new one on the stack worked where it happened to land on the last one's.)
std::unique_ptr<QQmlApplicationEngine> windowEngine;
QQmlApplicationEngine &WindowEngine() {
    if (!windowEngine) windowEngine = std::make_unique<QQmlApplicationEngine>();
    return *windowEngine;
}
// Closes the engine's windows, before what they read goes.
struct WindowCloser {
    QQmlApplicationEngine &engine;
    ~WindowCloser() {
        const auto roots = engine.rootObjects();
        qDeleteAll(roots);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
};

using WindowHook = std::function<void(QQuickWindow *, QObject *, QQuickItem *, Fixture &)>;
void CheckWindow(bool benchmark, QObject *voice = nullptr, const WindowHook &extra = {}, bool exercisePalette=true,
                 const QString &qmlImportDir=QStringLiteral(FOREVERTAS_QML_IMPORT_DIR)) {
    Fixture fixture;
    LocalControl local(fixture.tabs());
    QQmlApplicationEngine &engine = WindowEngine();
    Check(engine.rootObjects().isEmpty(), "the last test window is still open");
    engine.addImportPath(qmlImportDir);
    McpBridge mcp(fixture.tabs(), &engine, false);
    remote::RemoteSearch remote;
    fixture.controller().setRemoteSearch(&remote);
    const WindowCloser closer{engine};
    engine.setInitialProperties({
        {QStringLiteral("tabs"), QVariant::fromValue(fixture.object())},
        {QStringLiteral("localControl"), QVariant::fromValue(static_cast<QObject *>(&local))},
        {QStringLiteral("localVoice"), QVariant::fromValue(voice)},
        {QStringLiteral("mcp"), QVariant::fromValue(static_cast<QObject *>(&mcp))},
        {QStringLiteral("remote"), QVariant::fromValue(static_cast<QObject *>(&remote))}
    });
    // Give Qt's offscreen platform a normal-sized test window even on
    // platforms where the synthetic screen is only a single pixel.
    AppPreferences::Instance().setUiSetting(QStringLiteral("window"),
            QStringLiteral(R"({"state":"normal","x":0,"y":0,"width":1440,"height":900})"));
    engine.loadFromModule(QStringLiteral("ForeverTAS"), QStringLiteral("Main"));
    auto *const window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    Check(window != nullptr, "the shipped QML module failed to load");
    Check(engine.singletonInstance<QObject *>("ForeverTAS.Viewer", "DockDefaults") != nullptr,
          "the window's engine did not get the app's singletons");
    window->showNormal();
    window->resize(1440, 900);
    window->requestActivate();
    QTest::qWait(150);
    Check(window->width() >= 1240 && window->height() >= 580, "the test window was not laid out");
    QObject *const popup = window->findChild<QObject *>(QStringLiteral("localCommandPalette"));
    Check(popup && !popup->property("visible").toBool(), "palette not closed on start");
    auto *trail = FindVisual(window->contentItem(), QStringLiteral("localActionTrail"));
    Check(trail != nullptr, "missing local trail");
    popup->setProperty("cueMode", 0);
    if (extra) extra(window, popup, trail, fixture);
    if(!exercisePalette)return;
    // Legacy keyboard contracts here cover the explicit no-motion mode.
    popup->setProperty("cueMode",2);
    QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
    QTest::qWait(100);
    Check(popup->property("visible").toBool(), "Ctrl+E did not open the palette");
    auto *field = window->activeFocusItem();
    Check(field && field->objectName() == QStringLiteral("localCommandField"), "no field focus");
    auto type = [&](const char *text) {
        for (const char *p = text; *p; ++p) QTest::keyClick(window, *p);
    };
    QTest::keyClick(window, Qt::Key_V);
    Check(field->property("text").toString() == "v", "V was stolen from the command text field");
    QTest::keyClick(window, Qt::Key_Backspace);
    auto *history = window->findChild<EditHistory *>(QStringLiteral("editHistory"));
    Check(history != nullptr, "missing window Undo history");
    const auto before = BrakeFixture(fixture.controller());
    history->reset();
    Check(QMetaObject::invokeMethod(popup, "renew"), "cannot renew command after setup");
    type("disable all passes that modify brake inputs");
    Check(fixture.controller().modifierPasses() == before, "partial typed edit");
    Check(!trail->isVisible(), "partial typing created a cue");
    QTest::keyClick(window, Qt::Key_Return);
    Check(fixture.controller().modifierPasses() == WithBrakeOff(before) && !trail->isVisible(),
          "typed command should apply immediately with no impersonating cursor");
    Check(QMetaObject::invokeMethod(popup, "undoPassEdit") && fixture.controller().modifierPasses() == before,
          "typed one-step Undo");
    type("disable brake writing passes except the first matching one");
    Check(fixture.controller().modifierPasses() == before, "typed subset prefix mutated passes");
    QTest::keyClick(window, Qt::Key_Return);
    Check(fixture.controller().modifierPasses() == WithBrakeExceptFirstOff(before) && !trail->isVisible(),
          "standard typed palette did not apply exact subset without a fake cursor");
    Check(QMetaObject::invokeMethod(popup, "undoPassEdit") && fixture.controller().modifierPasses() == before,
          "typed palette didn't undo one native pass subset");
    type("speed 2");
    Check(fixture.viewer().playbackSpeed() == 1, "typing acted before Enter");
    QTest::keyClick(window, Qt::Key_Return);
    Check(fixture.viewer().playbackSpeed() == 2, "Enter did not change playback rate");
    if (benchmark) {
        // Exclude entering the text. Include actual Qt event delivery, the
        // QML handler, C++ dispatch, controller change and QML result binding.
        auto *const response = popup->findChild<QObject *>(QStringLiteral("localCommandResponse"));
        Check(response != nullptr, "missing response label");
        Measure("Qt Enter -> controller -> QML label (pre-paint)", 2000, [&](int i) {
            QTest::keyClick(window, Qt::Key_Return);
            const int speed = (i % 2) + 1;
            if (fixture.viewer().playbackSpeed() != speed ||
                response->property("text").toString() != QStringLiteral("Playback speed: %1x").arg(speed))
                throw std::runtime_error("keyboard benchmark failed");
        }, [&](int i) {
            if ((i % 50) == 0) QCoreApplication::processEvents();
            field->setProperty("text", i % 2 ? QStringLiteral("speed 2") : QStringLiteral("speed 1"));
            if (!QMetaObject::invokeMethod(popup, "renew")) throw std::runtime_error("input setup failed");
        });
    }
    type("horizon 12s");
    const auto original = fixture.controller().simulationHorizonMs();
    QTest::keyClick(window, Qt::Key_Return);
    QTest::keyClick(window, Qt::Key_Return);
    Check(popup->property("reviewing").toBool() && fixture.controller().simulationHorizonMs() == original,
          "ordinary Enter bypassed review");
    QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
    Check(fixture.controller().simulationHorizonMs() == QStringLiteral("12000"), "Ctrl+Enter failed");
    type("horizon 10s");
    QTest::keyClick(window, Qt::Key_Return);
    const QVariant result = popup->property("result");
    const QString staged = result.metaType() == QMetaType::fromType<QJSValue>()
            ? result.value<QJSValue>().property(QStringLiteral("ticket")).toString() : Ticket(result.toMap());
    Check(!staged.isEmpty() && staged != QStringLiteral("undefined"), "could not read staged ticket");
    QTest::keyClick(window, Qt::Key_Escape);
    QTest::qWait(80);
    Check(!trail->isVisible(), "typed cancellation must not paint a fake cursor");
    Check(!popup->property("visible").toBool() && Status(local.confirm(staged)) == QStringLiteral("stale") &&
          fixture.controller().simulationHorizonMs() == QStringLiteral("12000"), "Escape failed to revoke edit");
    Check(!mcp.enabled() && !mcp.listening(), "palette enabled the MCP server");
    window->hide();
    QCoreApplication::processEvents();
}

// A guided visit transitions into an ordinary review. The event that
// activates its visible Apply button must not first discard the ticket.
void CheckGuidedReviewApprovalInput() {
    Fixture fixture;
    LocalControl control(fixture.tabs());
    auto &preferences = AppPreferences::Instance();
    const auto previousWorkers = preferences.cpuWorkerCount();
    const auto previousAutoApply = preferences.voiceRunClearCommands();
    const QScopeGuard restore([&]{
        preferences.setCpuWorkerCount(previousWorkers);
        preferences.setVoiceRunClearCommands(previousAutoApply);
    });
    preferences.setVoiceRunClearCommands(false);
    QWindow window;
    control.watchGuidedInput(&window);
    QSignalSpy interrupted(&control, &LocalControl::guidedInterrupted);
    const auto prepare = [&] {
        preferences.setCpuWorkerCount(QStringLiteral("2"));
        const auto result=control.submitPresented(control.begin(),QStringLiteral("use 1 cpu worker"));
        Check(Status(result)=="prepared" && !Ticket(result).isEmpty(),
              "worker preference did not prepare a guided visit");
        return Ticket(result);
    };
    const auto card = [&] {
        const auto ticket = prepare();
        Check(control.markGuidedArrival(ticket,QStringLiteral("settings.cpu_workers"),1),"guided arrival lost the owned target");
        const auto result=control.finishGuided(ticket);
        Check(Status(result)=="review" && !Ticket(result).isEmpty()
              && preferences.cpuWorkerCount()==QLatin1String("2"),"cursor arrival skipped review or edited the value");
        return Ticket(result);
    };
    const auto press = [&] {
        QMouseEvent event(QEvent::MouseButtonPress,QPointF(3,3),QPointF(3,3),
                          Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QCoreApplication::sendEvent(&window,&event);
    };
    const auto key = [&](int value,Qt::KeyboardModifiers modifiers) {
        QKeyEvent event(QEvent::KeyPress,value,modifiers);
        QCoreApplication::sendEvent(&window,&event);
    };

    auto ticket=card();
    press();
    Check(Status(control.confirm(ticket))=="ok" && preferences.cpuWorkerCount()==QLatin1String("1")
          && interrupted.isEmpty(),"Apply click revoked a completed guided review");
    Check(Status(control.confirm(ticket))=="stale","approved review was not single use");
    ticket=card();
    key(Qt::Key_Return,Qt::NoModifier);
    Check(preferences.cpuWorkerCount()==QLatin1String("2"),"ordinary Enter acted on a pending review");
    key(Qt::Key_Return,Qt::ControlModifier);
    Check(Status(control.confirm(ticket))=="ok" && preferences.cpuWorkerCount()==QLatin1String("1")
          && interrupted.isEmpty(),"Ctrl+Enter input revoked a completed guided review");

    // A key held since before the visit (the talk key) goes on sending presses: they interrupt nothing.
    ticket=prepare();
    {
        const auto held=[&](QEvent::Type type,quint64 stamp,bool repeat) {
            QKeyEvent event(type,Qt::Key_V,Qt::NoModifier,55,0,0,QStringLiteral("v"),repeat);
            event.setTimestamp(stamp);
            QCoreApplication::sendEvent(&window,&event);
        };
        for (int i=0;i<4;++i) held(QEvent::KeyPress,1000+quint64(i)*30,true);
        held(QEvent::KeyRelease,1200,false);
        held(QEvent::KeyPress,1200,false);  // X11: one timestamp, not marked as a repeat
        Check(interrupted.isEmpty(),"a held key interrupted a guided visit");
        held(QEvent::KeyRelease,1300,false);
        held(QEvent::KeyPress,1400,false);
        Check(interrupted.size()==1 && Status(control.finishGuided(ticket))=="stale","a new key press no longer interrupts");
        interrupted.clear();
    }

    ticket=prepare();
    press();
    Check(Status(control.finishGuided(ticket))=="stale" && interrupted.size()==1
          && preferences.cpuWorkerCount()==QLatin1String("2"),"human input during cursor guidance must still cancel it");
    ticket=card();
    fixture.controller().setSimulationHorizonMs(QStringLiteral("7000"));
    press();
    Check(Status(control.confirm(ticket))=="stale" && preferences.cpuWorkerCount()==QLatin1String("2"),
          "a changed setup must still prevent review approval");
    ticket=card();
    fixture.tabs().newTab();
    key(Qt::Key_Return,Qt::ControlModifier);
    Check(Status(control.confirm(ticket))=="stale" && preferences.cpuWorkerCount()==QLatin1String("2"),
          "a changed tab must still prevent review approval");
    ticket=card();
    control.cancel();
    Check(Status(control.confirm(ticket))=="stale" && preferences.cpuWorkerCount()==QLatin1String("2"),
          "cancelling the review did not revoke it");
}

// A native ticket becoming stale is not enough: never leave a review card
// labelled for a different map/tab. Use the actual QML components, not ASR.
void CheckReviewContext() {
    CheckWindow(false, nullptr, [](QQuickWindow *window, QObject *palette, QQuickItem *, Fixture &fixture) {
        auto &tabs = fixture.tabs();
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *local = qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        Check(bar && local, "missing voice/control");
        // A typed command's card is the command field's without the cursor; with it (as at first), the cursor goes to
        // the control and the card is then the voice bar's, as a spoken one.
        enum class Card { Typed, Guided, Spoken };
        for (const Card card : {Card::Typed, Card::Guided, Card::Spoken}) {
            const bool spoken = card != Card::Typed;
            palette->setProperty("cueMode", card == Card::Typed ? 2 : 0);
            for (const QString &change : {QStringLiteral("map"), QStringLiteral("switch"), QStringLiteral("close")}) {
                int original = tabs.currentIndex();
                tabs.newTab();
                const int target = tabs.currentIndex();
                QString ticket;
                if (card == Card::Spoken) {
                    const auto review = Send(*local, QStringLiteral("close this tab"));
                    Check(Status(review) == "review" && QMetaObject::invokeMethod(bar, "publish",
                        Q_ARG(QVariant, QVariant(review)), Q_ARG(QVariant, QVariant(false))), "missing native spoken review");
                    ticket = Ticket(review);
                    Check(bar->property("pendingReview").toBool(), "spoken card did not appear");
                } else {
                    Check(QMetaObject::invokeMethod(palette, "open") &&
                          Until([&]{return palette->property("opened").toBool();}, 1200), "open command field");
                    auto *field = window->activeFocusItem();
                    Check(field && field->objectName() == QLatin1String("localCommandField") &&
                          field->setProperty("text", QStringLiteral("close this tab")) && QMetaObject::invokeMethod(palette,"send"),
                          "the command field did not take the command");
                    Check(card == Card::Typed ? palette->property("reviewing").toBool()
                                              : Until([&]{return bar->property("pendingReview").toBool();}, 5000),
                          card == Card::Typed ? "typed card did not appear" : "no card after the cursor's visit");
                    const auto r = card == Card::Typed ? palette->property("result") : bar->property("outcome");
                    ticket = r.metaType() == QMetaType::fromType<QJSValue>()
                        ? r.value<QJSValue>().property(QStringLiteral("ticket")).toString() : Ticket(r.toMap());
                }
                Check(!ticket.isEmpty() && ticket != QLatin1String("undefined"), "missing native review ticket");
                // Only change TAS metadata here. Decoding the file is a different test.
                if (change == QLatin1String("map"))
                    tabs.current()->tas()->setMap(QStringLiteral("fixture/B02-Race.Challenge.Gbx"), QStringLiteral("B02"), QStringLiteral("B02"));
                else if (change == QLatin1String("switch")) tabs.setCurrentIndex(original);
                else tabs.closeTab(target);
                const auto count = tabs.count();
                Check(Until([&]{return spoken ? !bar->property("pendingReview").toBool() : !palette->property("visible").toBool();}, 1200),
                      "old review stayed visible after a tab or map transition");
                Check(Status(local->confirm(ticket)) == "stale" && tabs.count() == count, "old review touched a surviving tab");
                if (change != QLatin1String("close")) tabs.closeTab(target);
            }
        }
    }, false);
}

// The voice bar beside the tabs: each of its buttons as wide as what it says, none over another, the tabs or the new tab
// button (reported: the microphone's "Ready" lay over its neighbours).
void CheckVoiceBarRoom() {
    QQmlComponent component(&WindowEngine());
    component.setData("import QtQml\nQtObject {\n"
                      "  property bool ready: true; property bool preparing: false; property bool listening: false\n"
                      "  property bool finishing: false; property bool capturing: false; property bool monitoring: false\n"
                      "  property real inputLevel: 0; property string recognizerName: ''; property var modelInstaller: null\n"
                      "  function prepare() {} function cancel() {} function monitor() {} function discardMonitorTail() {}\n"
                      "}", QUrl());
    const std::unique_ptr<QObject> voice(component.create());
    Check(voice != nullptr, "no stand-in for the voice module");
    CheckWindow(false, voice.get(), [&](QQuickWindow *window, QObject *, QQuickItem *, Fixture &fixture) {
        auto *const bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        Check(bar != nullptr, "missing voice bar");
        for (int i = 0; i < 12; ++i) fixture.tabs().newTab();
        struct State { const char *name; bool armed, muted, always, preparing, listening, capturing, finishing; const char *prepared; };
        const State states[] = {{"Off", false, true, false, false, false, false, false, ""},
                                {"Ready", true, true, false, false, false, false, false, ""},
                                {"Loading", true, true, false, true, false, false, false, ""},
                                {"Listening", true, false, false, false, true, true, false, ""},
                                {"Listening", true, false, true, false, true, true, false, ""},
                                {"Thinking", true, true, false, false, false, false, true, ""},
                                {"Applying", true, true, false, false, false, false, false, "ticket"},
                                {"Muted", true, true, true, false, false, false, false, ""}};
        int seen = 0, problems = 0;
        const auto note = [&](bool okay, const std::string &what) {
            if (!okay) std::cerr << "  " << what << '\n', ++problems;
        };
        // (a row places its buttons before the next frame)
        const auto settled = [&] {
            const auto place = [&](const char *name) {
                auto *const item = FindVisual(window->contentItem(), QString::fromLatin1(name));
                return item && item->isVisible() ? item->mapRectToScene(item->boundingRect()) : QRectF();
            };
            QList<QRectF> last;
            int same = 0;
            for (int i = 0; i < 100 && same < 3; ++i) {
                const QList<QRectF> now{place("tasTabViewport"), place("localVoiceCancel"), place("voiceListenToggle"), place("localVoiceMic")};
                same = now == last ? same + 1 : 0;
                last = now;
                window->update();
                QTest::qWait(8);
            }
        };
        for (const double zoom : {1.0, 1.3, 1.6}) {
            QMetaObject::invokeMethod(window, "setZoom", Q_ARG(QVariant, QVariant(zoom)));
            // (a 2560x1440 screen, the same at 125 % and 150 %, and others)
            for (const int width : {2560, 2048, 1707, 1920, 1600, 1280}) {
                window->resize(width, width > 1700 && width != 1920 ? width * 9 / 16 : 900);
                for (const State &state : states) {
                    bar->setProperty("alwaysListening", state.always);
                    bar->setProperty("armed", state.armed);
                    bar->setProperty("muted", state.muted);
                    bar->setProperty("prepared", QString::fromLatin1(state.prepared));
                    voice->setProperty("preparing", state.preparing);
                    voice->setProperty("listening", state.listening);
                    voice->setProperty("capturing", state.capturing);
                    voice->setProperty("finishing", state.finishing);
                    settled();
                    const std::string at = std::string(state.name) + " at " + std::to_string(width) + " wide, zoom " + std::to_string(zoom);
                    Check(bar->property("displayState").toString() == QLatin1String(state.name), ("the microphone does not say " + at).c_str());
                    if (const QString folder = qEnvironmentVariable("FOREVERTAS_LAYOUT_CAPTURE_DIR"); !folder.isEmpty() && zoom == 1.0) {
                        const QImage whole = window->grabWindow();
                        const int high = qRound(90 * whole.devicePixelRatio()), wide = qRound(520 * whole.devicePixelRatio());
                        whole.copy(whole.width() - wide, 0, wide, high).save(QStringLiteral("%1/%2-%3-%4%5.png").arg(folder).arg(width)
                                .arg(whole.devicePixelRatio()).arg(QLatin1String(state.name), QLatin1String(state.always ? "-always" : "")));
                    }
                    QList<QPair<QString, QRectF>> places;
                    for (const char *name : {"tasTabViewport", "localVoiceCancel", "voiceListenToggle", "localVoiceMic", "newTabButton"}) {
                        auto *const item = FindVisual(window->contentItem(), QString::fromLatin1(name));
                        Check(item != nullptr, name);
                        if (!item->isVisible()) continue;
                        const QRectF place = item->mapRectToScene(item->boundingRect());
                        // (what the button draws: its icon and text, not only its frame)
                        QRectF drawn = place;
                        if (auto *const content = item->property("contentItem").value<QQuickItem *>();
                            content != nullptr && place.width() < 400) {
                            QRectF inside(content->position(), QSizeF(std::max(content->width(), content->implicitWidth()), content->height()));
                            drawn = item->mapRectToScene(inside);
                            if (!place.adjusted(-0.6, -0.6, 0.6, 0.6).contains(drawn))
                                std::cerr << name << ": " << drawn.width() << " px to draw in " << place.width() << '\n';
                            note(place.adjusted(-0.6, -0.6, 0.6, 0.6).contains(drawn), "a button is too small for its text: " + at);
                        }
                        note(place.left() >= 0 && place.right() <= window->width() + 0.6, "a button is outside the window: " + at);
                        places.push_back({QString::fromLatin1(name), place});
                    }
                    Check(places.size() >= 3, "the voice bar does not show");
                    for (qsizetype i = 1; i < places.size(); ++i) {
                        if (places[i - 1].second.right() > places[i].second.left() + 0.6)
                            std::cerr << places[i - 1].first.toStdString() << " ends at " << places[i - 1].second.right() << ", "
                                      << places[i].first.toStdString() << " starts at " << places[i].second.left() << '\n';
                        note(places[i - 1].second.right() <= places[i].second.left() + 0.6, "two of the top right's controls overlap: " + at);
                    }
                    // nothing else writes or has a button there, whichever part of the window it is of
                    auto *const strip = FindVisual(window->contentItem(), QStringLiteral("tabStrip"));
                    const QRectF corner = bar->mapRectToScene(bar->boundingRect()).united(places.back().second);
                    const std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                        if (item == strip || !item->isVisible() || item->opacity() < 0.01) return;
                        const bool writes = !item->property("text").toString().isEmpty() || item->inherits("QQuickAbstractButton");
                        const QRectF place = item->mapRectToScene(item->boundingRect()).intersected(corner);
                        if (writes && place.width() > 1.0 && place.height() > 1.0) {
                            std::cerr << item->metaObject()->className() << ' ' << item->objectName().toStdString() << " \""
                                      << item->property("text").toString().left(40).toStdString() << "\"\n";
                            note(false, "something else lies over the voice bar: " + at);
                        }
                        for (auto *const child : item->childItems()) look(child);
                    };
                    look(window->contentItem());
                    ++seen;
                }
            }
        }
        bar->setProperty("alwaysListening", false);
        bar->setProperty("armed", false);
        QMetaObject::invokeMethod(window, "setZoom", Q_ARG(QVariant, QVariant(1.0)));
        Check(problems == 0, "the voice bar lacks room");
        std::cout << "voice bar: " << seen << " states, widths and zooms, nothing overlaps\n";
    }, false);
}

void CheckFoldedGuidance() {
    CheckWindow(false, nullptr, [](QQuickWindow *window, QObject *palette,
                                   QQuickItem *trail, Fixture &) {
        auto *dock = FindVisual(window->contentItem(), "dockSpace");
        auto *layout = dock ? qobject_cast<DockLayoutModel *>(
                dock->property("layout").value<QObject *>()) : nullptr;
        auto *bar = FindVisual(window->contentItem(), "localVoiceControl");
        Check(layout && bar && window->isActive(), "guided dock fixture did not activate");
        const auto group = layout->groupOf("search");
        Check(!group.isEmpty() && layout->groupOf("passes") == group,
              "Search and Passes must be in the same default dock group");
        layout->setGroupStyle(group, "stacked");
        layout->setSectionExpanded(group, "passes", true);
        layout->setSectionExpanded(group, "search", false);
        auto state = [&](const char *id) {
            return layout->sections(group, 640).value(QLatin1String(id)).toMap().value("expanded").toBool();
        };
        Check(state("passes") && !state("search") && layout->isOpen("search"),
              "Search must be open but folded, not closed or disabled");
        auto &preferences = AppPreferences::Instance();
        preferences.setCpuWorkerCount("2");
        preferences.setVoiceRunClearCommands(false);
        QSignalSpy steps(trail, SIGNAL(observed(QString,int,int)));
        QSignalSpy arrivals(trail, SIGNAL(aboutToAct(QString,int,int)));

        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
        Check(Until([&]{return palette->property("opened").toBool();}, 1200),
              "Ctrl+E did not open the native command field");
        auto *field = window->activeFocusItem();
        Check(field && field->objectName() == "localCommandField" &&
              field->setProperty("text", QStringLiteral("use 1 cpu worker")),
              "typed worker command did not reach the field");
        QTest::keyClick(window, Qt::Key_Return);
        const bool opened = Until([&]{return state("search");}, 5100);
        if (!opened) {
            for (const auto &event : arrivals)
                std::cout << "Arrival: " << event[0].toString().toStdString() << '\n';
            std::cout << "Palette: " << palette->property("result").toMap().value("status").toString().toStdString()
                      << "; notice: " << bar->property("reply").toString().toStdString()
                      << "; target: " << trail->property("targetKey").toString().toStdString() << '\n';
        }
        Check(opened, "guided cursor did not open the folded Search section");
        Check(state("passes") && preferences.cpuWorkerCount() == QLatin1String("2"),
              "guidance folded an unrelated section or applied before review");
        const auto seen = [&](const QString &step) {
            return std::any_of(steps.cbegin(), steps.cend(), [&](const auto &event) {
                return !event.isEmpty() && event[0].toString() == step;
            });
        };
        Check(Until([&]{return bar->property("pendingReview").toBool() &&
                              seen(QStringLiteral("panel:search")) &&
                              seen(QStringLiteral("apply:settings.cpu_workers"));}, 6500),
              "visual cursor skipped the section header or real worker control");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        Check(Until([&]{return preferences.cpuWorkerCount() == QLatin1String("1");}, 1500),
              "review approval did not apply once");
    }, false);
}

void CheckDockHeaderStability() {
    CheckWindow(false, nullptr, [](QQuickWindow *window, QObject *, QQuickItem *, Fixture &) {
        auto *dock = FindVisual(window->contentItem(), "dockSpace");
        auto *layout = dock ? qobject_cast<DockLayoutModel *>(
                dock->property("layout").value<QObject *>()) : nullptr;
        Check(layout && layout->revealPanel("search"), "could not reveal the native Search panel");
        layout->setHeaderShown("search", true);
        const auto groupId = layout->groupOf("search");
        QVariantMap group;
        for (const auto &row : layout->groups())
            if (row.toMap().value("id") == groupId) group = row.toMap();
        Check(group.value("width").toDouble() > 200, "test dock does not have a usable top edge");
        const auto edge = dock->mapToScene(QPointF(group.value("x").toDouble() + 100,
                                                   group.value("y").toDouble() + 2)).toPoint();
        QTest::qWait(200);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, edge);
        Check(layout->headerShown("search"), "an ordinary click on the visible dock top edge hid its header");
        layout->setHeaderShown("search", false);
        Check(!layout->headerShown("search"), "explicit View > Header action no longer hides the header");
        QTest::qWait(200);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, edge);
        Check(layout->headerShown("search"), "the old top-edge recovery control did not restore a hidden header");
    }, false);
}

void CheckConditionCaret() {
    CheckWindow(false, nullptr, [](QQuickWindow *window, QObject *, QQuickItem *, Fixture &fixture) {
        auto *dock = FindVisual(window->contentItem(), "dockSpace");
        auto *layout = dock ? qobject_cast<DockLayoutModel *>(
                dock->property("layout").value<QObject *>()) : nullptr;
        Check(layout && layout->revealPanel("conditions"), "could not open the native Conditions");
        fixture.controller().setConditionScript(QStringLiteral("car.position.x > 0\ncar.position.y < 6\ncar.position.z > 3"));
        auto *field = FindVisual(window->contentItem(), "conditionScriptTextArea");
        Check(field && field->isVisible() && field->isEnabled(), "the live condition editor is absent");
        const auto at = [&] { return field->property("cursorPosition").toInt(); };
        const auto line2 = [&] { return field->property("text").toString().indexOf(QLatin1Char('\n')) + 1; };
        field->forceActiveFocus();
        Check(field->hasActiveFocus() && field->setProperty("cursorPosition", line2() + 2),
              "could not place the native caret in the middle line");
        QTest::keyClick(window, Qt::Key_Up);
        Check(at() == 2, "Up did not keep its original column");
        QTest::keyClick(window, Qt::Key_Backspace);
        Check(at() == 1, "Backspace did not move the caret left");
        QTest::keyClick(window, Qt::Key_Down);
        Check(at() == line2() + 1, "Down used the old column after Backspace instead of the current one");
        QTest::keyClick(window, Qt::Key_Up);
        QTest::keyClick(window, Qt::Key_A);
        Check(at() == 2, "a typed letter did not advance the caret");
        QTest::keyClick(window, Qt::Key_Down);
        Check(at() == line2() + 2, "Down used the old column after inserting a letter");
        fixture.controller().setConditionScript(QStringLiteral("car.position.x > 0\nx\ncar.position.y < 6"));
        Check(field->setProperty("cursorPosition", 6), "could not place the caret before a short line");
        QTest::keyClick(window, Qt::Key_Down);
        Check(at() == line2() + 1, "Down did not clamp to the short line's end");
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        Check(at() == line2() + 2 + 6 && field->property("selectionStart").toInt() == line2() + 1,
              "consecutive Down lost its visual column or Shift selection anchor");
        QTest::keyClick(window, Qt::Key_Up, Qt::ShiftModifier);
        Check(at() == line2() + 1 && field->property("selectedText").toString().isEmpty(),
              "reversing a Shift selection did not restore the anchor");
    }, false);
}

void CheckPoseYawScrub() {
    CheckWindow(false, nullptr, [](QQuickWindow *window, QObject *, QQuickItem *, Fixture &fixture) {
        auto *controller = &fixture.controller();
        auto *model = controller->poseTargets();
        model->setEditingEnabled(true);
        const int index = model->addTarget(0, 0, 0, QQuaternion());
        Check(index >= 0 && model->editedIndex() == index, "cannot make a disposable editable pose");
        Check(model->setRotationComponent(index, "yaw", "178"), "cannot place yaw before its wrap point");
        QQmlComponent cc(qmlEngine(window), QUrl("qrc:/qt/qml/ForeverTAS/qml/TriggerPoseEditor.qml"));
        std::unique_ptr<QObject> o(cc.createWithInitialProperties({
            {"controller", QVariant::fromValue(static_cast<QObject *>(controller))},
            {"viewer", QVariant::fromValue(static_cast<QObject *>(&fixture.viewer()))}
        }));
        auto *editor = qobject_cast<QQuickItem *>(o.get());
        Check(editor != nullptr, qPrintable(cc.errorString()));
        editor->setParentItem(window->contentItem());
        editor->setZ(3000); editor->setX(420); editor->setY(270); editor->setWidth(330);
        QTest::qWait(100);
        auto *field = FindVisual(editor, "angleField_yaw");
        Check(field && field->isVisible() && field->isEnabled(), "the normal yaw scrub field is absent");
        const auto drag = [&](int pixels) {
            const auto start = field->mapToScene(QPointF(field->width()/2, field->height()/2)).toPoint();
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(window, start + QPoint(pixels, 0), 35);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start + QPoint(pixels, 0));
        };
        const auto angle = [&] { return model->editedTarget().value("yawDegrees").toDouble(); };
        drag(16); // Four whole-degree steps: +178 → -178.
        Check(angle() == -178, "dragging yaw past +180 stopped at the boundary instead of continuing");
        drag(-16);
        Check(angle() == 178, "reverse yaw drag did not cross the wrap point continuously");
    }, false);
}

void CheckVelocityDirectionLayers(const QString &packs, const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    CheckWindow(false, nullptr, [&](QQuickWindow *window, QObject *, QQuickItem *, Fixture &fixture) {
        auto &search = fixture.controller();
        auto &viewer = fixture.viewer();
        search.setReplayPath(replay);
        Check(Until([&]{return viewer.loaded() && !viewer.loading() && viewer.tickCount() >= 10;}, 25000),
              "cannot load the real replay for the velocity overlay");
        viewer.setTimeMs(1000);
        auto *overlay = FindVisual(window->contentItem(), "evaluationRaceOverlay");
        auto *occluded = window->findChild<QObject *>("occludedVelocityDirection");
        Check(overlay && occluded, "the native velocity overlays are unavailable");
        auto flag = [&](const char *code) {
            QQmlExpression probe(qmlContext(overlay), overlay, QString::fromLatin1(code));
            const bool value = probe.evaluate().toBool();
            Check(!probe.hasError(), qPrintable(probe.error().toString()));
            return value;
        };
        search.setEvaluationTargetId("velocity");
        search.setEvaluationTargetSetting("mode", "projected");
        search.setEvaluationTargetSetting("directionX", "1");
        search.setEvaluationTargetSetting("directionY", "0");
        search.setEvaluationTargetSetting("directionZ", "0");
        search.setEvaluationTargetSetting("minAlignmentPercent", "80");
        search.setEvaluationTargetSetting("alignmentEnabled", "true");
        Check(Until([&]{
            QQmlExpression ready(qmlContext(overlay), overlay,
                                 "velocityVisual.axis.length > 0 && velocityVisual.arrow.length > 0 && velocityVisual.cone.length === 2");
            return ready.evaluate().toBool();
        }, 4000), "reference velocity direction and alignment overlays did not project");
        search.setEvaluationTargetSetting("alignmentEnabled", "false");
        Check(flag("velocityVisual.axis.length > 0 && velocityVisual.arrow.length === 0 && velocityVisual.cone.length === 0"),
              "a disabled alignment still drew arrows or the cone, or removed the projected scoring axis");
        viewer.setVisualStyle("target:velocity", "visible", true);
        viewer.setVisualStyle("target:velocity", "throughBlocks", false);
        Check(occluded->property("visible").toBool(), "occluded projected direction was not visible");
        search.setEvaluationTargetSetting("mode", "total");
        search.setEvaluationTargetSetting("directionMode", "point");
        Check(flag("velocityVisual.axis.length === 0 && !showsPoint") && !occluded->property("visible").toBool(),
              "unused velocity direction or aim point remained visible with Total speed");
        search.setEvaluationTargetSetting("alignmentEnabled", "true");
        Check(flag("showsPoint") && occluded->property("visible").toBool(),
              "reenabling alignment did not restore the direction and point");
    }, false);
}

// The same command when the group shows neither tabs nor sections: collapsed, or its header hidden.
void CheckGuidanceWithoutTabs() {
    for (const auto &style : {QStringLiteral("stacked"), QStringLiteral("side"), QStringLiteral("tabs")}) {
        CheckWindow(false, nullptr, [&](QQuickWindow *window, QObject *palette, QQuickItem *trail, Fixture &) {
            auto *dock = FindVisual(window->contentItem(), "dockSpace");
            auto *layout = dock ? qobject_cast<DockLayoutModel *>(
                    dock->property("layout").value<QObject *>()) : nullptr;
            auto *bar = FindVisual(window->contentItem(), "localVoiceControl");
            auto *search = FindVisual(window->contentItem(), "searchPanel");
            Check(layout && bar && search && window->isActive(), "guided dock fixture did not activate");
            const auto group = layout->groupOf("search");
            layout->setGroupStyle(group, style);
            layout->setCurrent(group, "passes");
            if (style == QLatin1String("tabs")) {
                layout->setHeaderShown("passes", false);
            } else {
                // (the layout is kept from one window to the next)
                if (!layout->isFloating(group)) layout->toggleFloating(group);
                layout->collapseSections(layout->groupOf("search"));
                layout->setCollapsed(layout->groupOf("search"), true);
            }
            QTest::qWait(700);
            Check(!search->property("onTop").toBool(), "Search must start out of view");
            if (style != QLatin1String("tabs"))
                Check(layout->isCollapsed(layout->groupOf("search")), "the group is not collapsed");
            auto &preferences = AppPreferences::Instance();
            preferences.setCpuWorkerCount("2");
            preferences.setVoiceRunClearCommands(false);
            QSignalSpy steps(trail, SIGNAL(observed(QString,int,int)));
            QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
            Check(Until([&]{return palette->property("opened").toBool();}, 1200),
                  "Ctrl+E did not open the native command field");
            auto *field = window->activeFocusItem();
            Check(field && field->objectName() == "localCommandField" &&
                  field->setProperty("text", QStringLiteral("use 1 cpu worker")),
                  "typed worker command did not reach the field");
            QTest::keyClick(window, Qt::Key_Return);
            const auto seen = [&](const QString &step) {
                return std::any_of(steps.cbegin(), steps.cend(), [&](const auto &event) {
                    return !event.isEmpty() && event[0].toString() == step;
                });
            };
            const bool offered = Until([&]{return bar->property("pendingReview").toBool() &&
                                                  seen(QStringLiteral("panel:search")) &&
                                                  seen(QStringLiteral("apply:settings.cpu_workers"));}, 6500);
            if (!offered)
                std::cout << style.toStdString() << " group: notice "
                          << bar->property("reply").toString().toStdString() << ", steps "
                          << [&] { QStringList names; for (const auto &event : steps) names << event[0].toString();
                                   return names.join(' '); }().toStdString()
                          << ", Search " << search->property("onTop").toBool() << ' ' << search->width() << 'x'
                          << search->height() << '\n';
            Check(offered && search->property("onTop").toBool(),
                  "the guided cursor did not open a panel whose tab or section is not shown");
            QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
            Check(Until([&]{return preferences.cpuWorkerCount() == QLatin1String("1");}, 1500),
                  "review approval did not apply once");
            layout->setHeaderShown("passes", true);
        }, false);
    }
}

void CheckPassSubsetVisible() {
    CheckWindow(false,nullptr,[](QQuickWindow *window,QObject *,QQuickItem *trail,Fixture &fixture) {
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *backend=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *history=window->findChild<EditHistory *>("editHistory");
        auto *selector=FindVisual(window->contentItem(),"modifierPassSelector");
        Check(bar && backend && history && selector,"pass subset graphical path missing real app controls");
        auto *dropdown=selector->property("popup").value<QObject *>();
        Check(dropdown!=nullptr,"no real pass dropdown");
        QSignalSpy arrivals(trail,SIGNAL(aboutToAct(QString,int,int))), acted(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy opens(dropdown,SIGNAL(visibleChanged())), picks(selector,SIGNAL(currentIndexChanged()));
        backend->bindHistory(history);
        auto &search=fixture.controller();
        const auto before=BrakeFixture(search);
        const auto after=WithBrakeExceptFirstOff(before);
        history->reset();
        QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
        auto launch=[&] {
            auto result=backend->stageSpeech(backend->begin(),kBrakeSubsetSpoken,1);
            Check(Status(result)=="prepared","spoken subset did not prepare a native visual route");
            bar->setProperty("prepared",Ticket(result));
            Check(QMetaObject::invokeMethod(bar,"publish",Q_ARG(QVariant,QVariant(result)),
                                           Q_ARG(QVariant,QVariant(true))),"could not activate existing real gesture route");
        };
        launch();
        int pending=0;
        const bool finished=Until([&] {
            if (search.modifierPasses()==after) return true;
            Check(writes.isEmpty() && search.modifierPasses()==before,"visible provisional flags became early writes");
            for (const int row:{4,5}) {
                auto *box=FindVisual(window->contentItem(),QStringLiteral("modifierPassEnabled%1").arg(row-1));
                if (box && box->isVisible() && !box->property("checked").toBool() &&
                    box->property("text").toString().contains("pending")) pending|=1<<(row-4);
            }
            return false;
        },7000);
        Check(finished && pending==3 && writes.size()==1 && opens.size()>=4 && picks.size()>=2,
              "subset did not visit both existing dropdowns/checkboxes before one native write");
        const QStringList expected{"open-pass-dropdown:4","select-pass:4","stage-pass:4",
                                   "open-pass-dropdown:5","select-pass:5","stage-pass:5","native-commit:0"};
        QStringList observed;
        int previous=0;
        for (const auto &event:acted) {
            const auto key=event[0].toString();
            if (key.startsWith(QStringLiteral("panel:"))) continue;
            const auto number=event[1].toInt(), frame=event[2].toInt();
            Check((frame>previous || (frame==previous && key=="native-commit")) &&
                  std::find(arrivals.cbegin(),arrivals.cend(),event)!=arrivals.cend(),
                  "mutation or visual step ran before its cursor reached the real control");
            previous=frame;
            observed<<key+QStringLiteral(":%1").arg(number);
        }
        Check(observed==expected,"visible trace included the spared row or skipped a selected one");
        std::cout << "Subset visible: " << observed.join(QStringLiteral(", ")).toStdString()
                  << "; one commit; pending mask=" << pending << '\n';
        Check(Status(Send(*backend,QStringLiteral("undo last pass edit")))=="ok" &&
              search.modifierPasses()==before && !history->canUndo(),"visual subset Undo was not one native history step");
        launch();
        Check(Until([&] { return trail->property("targetKey")=="select-pass"; },3500),
              "could not reproduce actual visible cancel point");
        QTest::keyClick(window,Qt::Key_Escape);
        Check(Until([&] { return !trail->property("active").toBool() && !dropdown->property("visible").toBool(); }) &&
              search.modifierPasses()==before,"Escape did not discard pending subset flags/popover");
    });
}

// Exercise the real typed popup, final spoken decision, renderer frame signals,
 // cursor continuity, nested program and the text-only consent sink in a disposable HOME.
void CheckC8Presentation() {
    // All feedback for this test has an unguessable test-only app directory;
    // never inspect an existing product/tester's transcript folder.
    const auto oldName=QCoreApplication::applicationName();
    QCoreApplication::setApplicationName("C8Fixture-"+QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto fixtureData=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    CheckWindow(false,nullptr,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *backend=qobject_cast<LocalControl*>(window->property("localControl").value<QObject*>());
        auto *history=window->findChild<EditHistory*>("editHistory");Check(bar&&backend&&history,"c8 native controls missing");
        auto &prefs=AppPreferences::Instance();prefs.setVoiceRunClearCommands(true);prefs.setVoiceConfirmConsequences(false);
        Check(!prefs.voiceFeedbackEnabled(),"feedback unexpectedly enabled by default");
        const QString path=QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("voice-feedback");
        Check(!QDir(path).exists(),"fixture already has a feedback directory");
        backend->bindHistory(history);auto &search=fixture.controller();search.setConditionScript("y > 5");history->reset();
        QSignalSpy before(trail,SIGNAL(aboutToAct(QString,int,int))),after(trail,SIGNAL(observed(QString,int,int)));
        auto typed=[&](const QString &line){
            QTest::keyClick(window,Qt::Key_E,Qt::ControlModifier);Check(Until([&]{return popup->property("visible").toBool();},1500),"Ctrl+E did not open");
            auto *field=FindVisual(window->contentItem(),"localCommandField");Check(field!=nullptr,"no command field");
            field->setProperty("text",line);field->forceActiveFocus();
            QTest::keyClick(window,Qt::Key_Return);
        };
        auto visited=[&](QString key){
            for(const auto &event:after)if(event[0].toString()==key && event[2].toInt()>0 && before.contains(event))return true;
            return false;
        };
        // A typed command at +0.5s, while the initial verifier still owns the
        // language module. Force completion explicitly so a fast host cannot
        // turn this into a warm-start test. These are normal shipped QML and
        // native entry points; the verdict gate alone is controlled.
        backend->beginVoiceStartup();auto gen=backend->nextVoiceLoad();
        QElapsedTimer sinceStartup;sinceStartup.start();QTest::qWait(500);
        typed("clear the condition");
        Check(Until([&]{return bar->property("warmTicket").toString().size()>0;},1000)&&
              sinceStartup.elapsed()>=500&&search.conditionScript()=="y > 5"&&bar->property("liveText")=="Getting voice ready…",
              "typed early final wasn't held with lightweight readiness text");
        auto *warmLabel=FindVisual(window->contentItem(),"voiceLiveTranscript");
        Check(warmLabel&&Until([&]{return warmLabel->isVisible() && warmLabel->opacity()>.05 &&
                  warmLabel->property("text")=="Getting voice ready…";},1000),"real transcript didn't display the pending check");
        backend->finishVoiceStartup(gen-1,true);
        Check(search.conditionScript()=="y > 5"&&bar->property("warmTicket").toString().size()>0,"obsolete verification released a command");
        backend->finishVoiceStartup(gen,true);
        Check(search.conditionScript()=="y > 5","typed warm command skipped its actual cursor presentation");
        Check(Until([&]{return search.conditionScript().isEmpty();},12000),"typed condition did not land");
        Check(visited("apply:search.clear_condition")&&visited("native-commit"),"no painted condition control before commit");
        QTest::qWait(620);Check(trail->property("hasRestingPoint").toBool()&&!trail->isVisible(),"cursor didn't retain a rest point");
        const auto rest=trail->property("restingPoint").toPointF();Check(!QDir(path).exists(),"opt-out wrote feedback");
        prefs.setVoiceFeedbackEnabled(true);
        before.clear();after.clear();
        typed("speed 2");Check(fixture.viewer().playbackSpeed()==1,"rate changed during keyboard event");
        Check(Until([&]{return trail->property("active").toBool();},2500),"second typed command never started guiding");
        Check(QLineF(trail->property("origin").toPointF(),rest).length()<2,"cursor jumped to microphone after fading");
        Check(Until([&]{return fixture.viewer().playbackSpeed()==2;},8000)&&visited("apply:viewer.speed"),"no painted rate landing");
        Check(Until([&]{return !QDir(path).entryList({"commands-*.jsonl"},QDir::Files).isEmpty();},2000),"typed command feedback missing");
        const auto file=QDir(path).filePath(QDir(path).entryList({"commands-*.jsonl"},QDir::Files).front());
        QFile f(file);Check(f.open(QIODevice::ReadOnly),"cannot read synthetic feedback");const auto row=QJsonDocument::fromJson(f.readLine()).object();
        Check(row["source"]=="typed"&&row["transcript"]=="speed 2"&&row["outcome"]=="ran"&&row["command"]=="viewer.speed"&&f.atEnd(),"typed feedback wrong or duplicated");f.close();
        // Final spoken control path without a real microphone. Full ASR is tested separately.
        before.clear();after.clear();const auto ticket=backend->begin();const QString utterance="the car must be travelling upwards";
        auto r=backend->speakFinal(ticket,utterance,{},1,true,true,true);
        Check(Status(r)=="prepared"&&r.value("command")=="voice.program","spoken condition program not staged");
        Check(search.conditionScript().isEmpty(),"spoken program wrote before cursor");
        Check(QMetaObject::invokeMethod(bar,"beginFeedback",Q_ARG(QVariant,QVariant("spoken")),Q_ARG(QVariant,QVariant("synthetic")),Q_ARG(QVariant,QVariant(utterance))),"feedback capture failed");
        bar->setProperty("prepared",Ticket(r));
        Check(QMetaObject::invokeMethod(bar,"publish",Q_ARG(QVariant,QVariant(r)),Q_ARG(QVariant,QVariant(true))),"spoken program didn't launch");
        Check(Until([&]{return !search.conditionScript().isEmpty();},12000)&&visited("program:condition")&&visited("native-commit"),"condition program did not land before actual edit");
        const auto receiptLines=[&]{QFile z(file);return z.open(QIODevice::ReadOnly)?z.readAll().count('\n'):-1;};
        // The receipt is handed to the feedback writer when the command's result comes back (after the landing; the
        // voice bar's feedbackInput is cleared then) and appended by the writer's thread: wait for that hand-over and
        // for the writer's queue (not for a time) before calling it missing.
        const auto receiptPending=[&]{const QVariant v=bar->property("feedbackInput");
            return v.canConvert<QVariantMap>()&&!v.toMap().isEmpty();};
        Check(Until([&]{return !receiptPending();},30000),"the spoken receipt was never handed to the feedback writer");
        AppPreferences::FlushVoiceFeedback();
        if(receiptLines()!=2){
            // which of the two: the receipt's lines as they are now
            QFile z(file);const QByteArray lines=z.open(QIODevice::ReadOnly)?z.readAll():QByteArray("<cannot open>");
            const std::string why="missing or duplicate spoken receipt: "+std::to_string(lines.count('\n'))+" line(s): "+
                    lines.left(600).replace('\n'," | ").toStdString();
            Check(false,why.c_str());
        }
        Check(f.open(QIODevice::ReadOnly),"cannot reopen synthetic feedback");f.readLine();const auto speech=QJsonDocument::fromJson(f.readLine()).object();f.close();
        Check(speech["source"]=="spoken"&&speech["transcript"]==utterance&&speech["outcome"]=="ran"&&speech["command"]=="voice.program","spoken feedback wrong");
        prefs.setVoiceFeedbackEnabled(false);
        // No direct caller may commit a generic presented request before its
        // actual painted destination. The ticket is consumed, not left live.
        const auto early=backend->submitPresented(backend->begin(),"set search end to 12.5s");
        const auto horizon=search.simulationHorizonMs();
        Check(Status(early)=="prepared"&&Status(backend->finishGuided(Ticket(early)))=="stale"&&search.simulationHorizonMs()==horizon,
              "pre-paint commit was possible");
        const auto passes=BrakeFixture(search);history->reset();after.clear();before.clear();
        typed("disable pass 3");
        Check(search.modifierPasses()==passes,"pass changed before native row selection");
        Check(Until([&]{return !search.modifierPasses().value(2).toMap().value("enabled").toBool();},11000)&&visited("select-pass")&&visited("pass:passes.set_one"),
              "ordinal pass changed without guiding to its real row and switch");
        after.clear();before.clear();
        search.setEvaluationTargetId(QString::fromLatin1(forevertas::kVelocityEvaluationId));
        typed("set target to point");
        Check(Until([&]{return search.evaluationTargetId()==QString::fromLatin1(forevertas::kPointTargetEvaluationId);},11000)&&visited("apply:search.set_target"),
              "actual Point target tile/commit missing");
        after.clear();before.clear();search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kBasicBruteForceSearchId));
        search.setSearchAlgorithmSetting("autoPromoteBest","true");
        typed("set strategy option build on each new best to off");
        Check(search.searchAlgorithmSettings().value("autoPromoteBest")=="true","strategy field changed before paint");
        Check(Until([&]{return search.searchAlgorithmSettings().value("autoPromoteBest")=="false";},11000)&&visited("apply:search.set_option"),
              "actual strategy switch missed its route");
        after.clear();before.clear();typed("set search end to 12.5s");
        Check(Until([&]{return search.simulationHorizonMs()=="12500";},9000)&&visited("apply:search.horizon"),
              "search horizon did not follow its field");
        after.clear();before.clear();
        const auto previous=search.modifierPasses();const auto script=search.conditionScript();history->flush();
        typed("set the timeframe to 0.1s to 0.5s, and the car must be travelling upwards");
        Check(search.modifierPasses()==previous&&search.conditionScript()==script,"compound operation edited before its route");
        Check(Until([&]{return search.modifierPasses()!=previous;},14000)&&visited("program-window-start")&&
              visited("program-window-end")&&visited("program:condition")&&visited("native-commit"),
              "window/condition program failed to visit actual selected pass fields before its atomic edit");
        auto edits=search.modifierPasses();int matched=0;
        for(int i=0;i<edits.size();++i){
            const auto row=edits[i].toMap();
            if(!row.value("enabled",true).toBool()){Check(edits[i]==previous[i],"disabled pass window changed");continue;}
            const auto fields=row.value("settings").toMap();
            if(fields.value("minTimeMs")=="100"&&fields.value("maxTimeMs")=="500")++matched;
        }
        const auto appliedScript=search.conditionScript();
        const auto enabled=std::count_if(previous.cbegin(),previous.cend(),[](const QVariant &v){
            return v.toMap().value("enabled",true).toBool();
        });
        Check(matched>0&&matched==enabled&&appliedScript!=script,"compound edit missed an enabled pass or its condition");
        Check(history->undo()&&search.modifierPasses()==previous&&search.conditionScript()==script,
              "native compound window edit did not undo as one step");
        Check(history->redo()&&search.modifierPasses()==edits&&search.conditionScript()==appliedScript,
              "native compound window and condition did not redo exactly");
        // The user explicitly picks one of two actual bound readings; a click
        // approves that reading, but still must not edit a pass ahead of the cursor.
        const auto opc=search.modifierPasses();const QString first="disable pass 1",second="disable pass 2";
        const QVariantList readings{QVariantMap{{"text",first},{"score",0.0}},QVariantMap{{"text",second},{"score",-1.0}}};
        auto offer=backend->offerSpeechAlternatives(backend->begin(),readings,first,true);
        const auto choices=offer.value("choices").toList();
        int picked=-1;for(int n=0;n<choices.size();++n)if(choices[n].toMap().value("text")==second)picked=n;
        Check(Status(offer)=="choices"&&picked>=0,"did not get both genuine alternative pass choices");
        before.clear();after.clear();
        const auto chosen=backend->clickAlternative(offer.value("offer").toString(),picked,true);
        Check(Status(chosen)=="prepared"&&search.modifierPasses()==opc,"explicit choice changed passes before guidance");
        bar->setProperty("prepared",Ticket(chosen));
        Check(QMetaObject::invokeMethod(bar,"publish",Q_ARG(QVariant,QVariant(chosen)),Q_ARG(QVariant,QVariant(true))),"chosen pass didn't launch");
        Check(Until([&]{return !search.modifierPasses().value(1).toMap().value("enabled").toBool();},9000)
              &&visited("select-pass")&&visited("pass:passes.set_one")&&visited("native-commit")
              &&search.modifierPasses().first()==opc.first(),"chosen pass didn't visit just the selected native edit");
        auto waitSpeech=[&]{
            backend->beginVoiceStartup();auto g=backend->nextVoiceLoad();
            const auto tid=backend->begin();auto v=backend->speakFinal(tid,"speed 4",{},-1,true,true,false);
            Check(Status(v)=="warming"&&Ticket(v)==tid&&fixture.viewer().playbackSpeed()==2,"early spoken final acted or vanished");
            return g;
        };
        QSignalSpy delayed(backend,&LocalControl::startupCommandFinished);
        QTest::qWait(500);auto g=waitSpeech();backend->finishVoiceStartup(g,false);
        Check(delayed.size()==1&&Status(delayed.last()[1].toMap())=="blocked"&&fixture.viewer().playbackSpeed()==2,
              "failed checker released a spoken action");
        g=waitSpeech();search.setConditionScript("y > 77");backend->finishVoiceStartup(g,true);
        Check(delayed.size()==2&&Status(delayed.last()[1].toMap())=="stale"&&fixture.viewer().playbackSpeed()==2,
              "queued spoken command survived a change of setup");
        g=waitSpeech();backend->cancel();backend->finishVoiceStartup(g,true);
        Check(delayed.size()==3&&Status(delayed.last()[1].toMap())=="cancelled"&&fixture.viewer().playbackSpeed()==2,
              "cancelled warm command executed");
        g=waitSpeech();backend->finishVoiceStartup(g,true);backend->finishVoiceStartup(g,true);
        Check(delayed.size()==4&&Status(delayed.last()[1].toMap())=="ok"&&fixture.viewer().playbackSpeed()==4,
              "successful spoken final didn't run exactly once after readiness");
    },false);
    // Only the two synthetic rows in this process's fresh fixture.
    VoiceFeedbackLog(QDir(fixtureData).filePath("voice-feedback")).clear();
    QDir().rmdir(QDir(fixtureData).filePath("voice-feedback"));
    QDir().rmdir(fixtureData);
    QCoreApplication::setApplicationName(oldName);
}
void CheckGuidanceDirect() {
    CheckWindow(false, nullptr, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(), "localVoiceControl");
        auto *notice = FindVisual(window->contentItem(), "localVoiceNotice");
        auto *backend = qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *history = window->findChild<EditHistory *>("editHistory");
        auto *selector = FindVisual(window->contentItem(), "modifierPassSelector");
        Check(bar && notice && backend && history && selector, "native parts missing");
        auto *selectorPopup = selector->property("popup").value<QObject *>();
        Check(selectorPopup != nullptr, "missing dropdown");
        QSignalSpy beforeTrail(trail, SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail, SIGNAL(observed(QString,int,int)));
        QSignalSpy popupState(selectorPopup, SIGNAL(visibleChanged())), picks(selector, SIGNAL(currentIndexChanged()));
        backend->bindHistory(history);
        auto &search = fixture.controller();
        const auto before = BrakeFixture(search);
        history->reset();
        QSignalSpy committed(&search, &SearchController::modifierPassesChanged);
        auto beginVoice = [&](const QString &text) {
            const auto response = backend->stageSpeech(backend->begin(), text, 1);
            Check(Status(response) == "prepared", "voice did not make a prepared plan");
            bar->setProperty("prepared", Ticket(response));
            Check(QMetaObject::invokeMethod(bar, "publish", Q_ARG(QVariant, QVariant(response)),
                                          Q_ARG(QVariant, QVariant(true))), "could not launch real guidance");
        };
        Proof proof;
        if (proof.enabled()) { proof.path += "/direct"; proof.clock.start(); }
        beginVoice(kBrake);
        int seen = 0, pending = 0;
        QElapsedTimer clock;
        clock.start();
        while (trail->property("active").toBool() && clock.elapsed() < 7500) {
            Check(!popup->property("visible").toBool(), "guidance opened the typed palette");
            if (proof.enabled() && proof.frames.size() < 142) proof.capture(window, trail);
            for (int i = 2; i < 5; ++i) {
                auto *box = FindVisual(window->contentItem(), QStringLiteral("modifierPassEnabled%1").arg(i));
                if (box && box->isVisible() && !box->property("checked").toBool() &&
                    box->property("text").toString().contains("pending")) pending |= 1 << (i-2);
            }
            if (afterTrail.size() > seen) {
                const auto x = afterTrail.last();
                std::cout << "At " << clock.elapsed() << " " << x.at(0).toString().toStdString() << "/" << x.at(1).toInt()
                          << " frame " << x.at(2).toInt() << "; real writes=" << committed.size() << "; provisional=" << pending << '\n';
                seen = afterTrail.size();
            }
            QTest::qWait(proof.enabled() ? 14 : 6);
        }
        if (proof.enabled()) { proof.capture(window, trail); proof.save(); }
        std::cout << "Causal pass gate: " << afterTrail.size() << " events, " << committed.size() << " commits, mask=" << pending
                  << ", painted=" << trail->property("paintedFrame").toInt() << ", receipt=" << bar->property("reply").toString().toStdString()
                  << ", noticeY=" << notice->y() << ", popup=" << popupState.size() << ", picks=" << picks.size() << std::endl;
        Check(search.modifierPasses() == WithBrakeOff(before) && committed.size() == 1 && pending == 7 &&
              notice->isVisible() && notice->y() > window->height()/2,
              "direct guided render sequence did not finish");
        VerifyPassTrail(beforeTrail, afterTrail, popupState, picks);
        Check(Status(Send(*backend, QStringLiteral("undo last pass edit"))) == "ok" && search.modifierPasses() == before,
              "native scoped transaction undo");
        beginVoice(QStringLiteral("speed 2"));
        Check(fixture.viewer().playbackSpeed() == 1 && trail->property("active").toBool(),
              "rate change preceded cursor arrival");
        Check(Until([&] { return fixture.viewer().playbackSpeed() == 2; }, 2500) &&
              afterTrail.last().at(0) == "native-commit", "playback path missed its target");
        QTest::qWait(550);
        beginVoice(kBrake);
        Check(Until([&] { return trail->property("targetKey") == "select-pass"; }, 2500), "missing popup stage before physical takeover");
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(106, 365));
        QTest::qWait(480);
        Check(!trail->property("active").toBool() && search.modifierPasses() == before &&
              !selectorPopup->property("visible").toBool(),
              "real user input didn't cancel popup/pending flags before any write");
        Check(Status(Send(*backend, QStringLiteral("speed 1"))) == "ok",
              "restore playback rate before the independent typed test");
    });
}

// Optional integration test: the pack and replay are the same read-only
// fixtures as the project's viewer tests. Never start a GPU or a remote job.
QString OptionLabelForTest(const QVariantList &options, const QString &id) {
    for (const auto &o : options) if (o.toMap().value("id").toString() == id) return o.toMap().value("label").toString();
    return id;
}
// Typed registry commands on a real replay: each read matches the native
// state, each edit is a review that changes nothing until confirmed, then one
// EditHistory step that the app's Undo reverts exactly.
// A spoken compound request applies as one program and one Undo; a part not
// understood or not allowed changes nothing.
// The app accepts exactly three typed target-edit recipes. An ordinary
// voiced, released program should apply at once and record exactly one Undo.
// Without a WASM argument this is a deterministic contract test, independent
// of the separately versioned recognizer and understanding module.
void CheckTargetGeometry(const QString &packs,const QString &replay,const QString &wasm,bool radialModule) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount("1");
    Fixture f;auto &s=f.controller();auto &v=f.viewer();LocalControl local(f.tabs());
    EditHistory h;h.setController(&s);h.setViewer(&v);local.bindHistory(&h);
    s.setReplayPath(replay);s.setSimulationHorizonMs("8000");s.setEvaluationTargetId("velocity");
    s.setBaseInputScript("0.00 press up\n");
    Check(Until([&]{return v.loaded() && !v.loading() && v.tickCount()>60;}),"target geometry needs an actual replay");
    v.setTimeMs(500);
    Check(Until([&]{return v.timeMs()==500;}),"show the operational tick");
    if(!wasm.isEmpty()) {
        QFile file(wasm);Check(file.open(QIODevice::ReadOnly),"open QA candidate");
        const auto error=CheckVoiceModuleFile(file.readAll());
        Check(error.isEmpty(),qPrintable(error));SetVoiceUnderstanding({});InstallVoiceModuleChain({ModuleFile(wasm)},"0.5.0");
    }
    // The target tile is one visible choice but both simulation IDs remain real.
    const auto listed=Send(local,"list targets");
    const auto labels=listed.value("data").toMap().value("labels").toStringList();
    Check(labels.count("Box or shape")==1 && labels.contains("Speed") && labels.contains("Car pose"),
          "target voice catalog must show the Box or shape family exactly once");
    const auto setBox=Send(local,"use a box target");
    const auto appliedBox=Status(setBox)=="review" ? local.confirm(Ticket(setBox)) : setBox;
    Check(Status(appliedBox)=="ok" && s.evaluationTargetId()=="volume-entry-time",
          "typed box command chooses the box member of the visible target family");
    h.flush();Check(h.undo() && s.evaluationTargetId()=="velocity","Edit Undo restores the prior target after a box choice");
    const auto undo=[&] {
        auto r=local.submitSpeech(local.begin(),"undo that",1.);
        Check(Status(r)=="ok","spoken Undo must undo just the last voice action");
    };
    const auto send=[&](QString text,QString op,QJsonObject args,bool typed=false) {
        if(wasm.isEmpty()) SetVoiceUnderstanding([=](const QJsonObject &req){
            if(req.value("transcript").toString()!=text) return AnswerLocalVoiceRequest(req);
            return QJsonObject{{"interface",1},{"id",req.value("id")},{"context_revision",req.value("context_revision")},
                {"kind","program"},{"steps",QJsonArray{QJsonObject{{"capability","setup."+op+"_v1"},{"args",args}}}}};
        });
        return typed ? Send(local,text) : local.submitSpeech(local.begin(),text,1.);
    };
    auto point=[&] {auto d=s.evaluationTargetSettings();return QVector3D(d["x"].toFloat(),d["y"].toFloat(),d["z"].toFloat());};
    auto near=[](QVector3D a,QVector3D b){return(a-b).length()<0.015f;};
    auto*boxes=s.cuboidTargets();Check(boxes,"box model");
    const auto old=s.evaluationTargetSettings();h.reset();auto initial=h.recordedSteps();
    // Every target's stored settings, the Point's included (absent until a point is first placed).
    const auto storedTargets=[&]{QVariantMap m;const auto all=s.setup()->values();
        for(auto it=all.cbegin();it!=all.cend();++it) if(it.key().startsWith("configuration/")) m.insert(it.key(),it.value());
        return m;};
    const auto storedBefore=storedTargets();
    const auto p=send("put the target point 5 m in front of the car","point_place",{{"frame","car"},{"ahead_m",5}});
    Check(Status(p)=="ok" && s.evaluationTargetId()=="point-target" && h.recordedSteps()==initial+1,"explicit point selection and placement must be one direct action");
    const auto &frames=v.selectedRunFrames();QVector3D a,b;
    for(const auto &frame:frames) {
        if(frame.timeMs<=470)a=frame.position;
        if(frame.timeMs>=530){b=frame.position;break;}
    }
    auto direction=b-a;direction.setY(0);Check(direction.length()>0.05f,"moving car at placement tick");
    Check(near(point(),v.carPosition()+direction.normalized()*5.f),"point must be 5 metres along the moving car, not 0.5m or a box");
    undo();Check(s.evaluationTargetId()=="velocity" && s.evaluationTargetSettings()==old,"spoken Undo restores previous target and active settings");
    Check(storedTargets()==storedBefore,"spoken Undo left the undone point in the Point target's stored settings");
    auto world=send("place a point target at x 10 y 5 z -12","point_place",{{"frame","world"},{"x_m",10},{"y_m",5},{"z_m",-12}});
    Check(Status(world)=="ok" && near(point(),{10,5,-12}),"absolute point");
    h.undo();Check(s.evaluationTargetId()=="velocity" && s.evaluationTargetSettings()==old,"Edit Undo restores the previous target");
    Check(storedTargets()==storedBefore,"Edit Undo left the undone point in the Point target's stored settings");
    const auto typedPoint=send("put the target point 5 m in front of the car","point_place",{{"frame","car"},{"ahead_m",5}},true);
    Check(Status(typedPoint)=="ok" && s.evaluationTargetId()=="point-target","typed point placement");
    const auto originalPoint=point();
    const auto typedMove=send("move it 3 m left","target_translate",{{"frame","car"},{"left_m",3}},true);
    const auto movedPoint=point();
    Check(Status(typedMove)=="ok" && std::abs((movedPoint-originalPoint).length()-3.f)<0.02f,"typed relative move");
    const auto atVelocity=[&]{return s.evaluationTargetId()=="velocity" && s.evaluationTargetSettings()==old;};
    Check(Status(Send(local,"undo"))=="ok" && near(point(),originalPoint),"first voice Undo restores the previous point");
    Check(Status(Send(local,"undo"))=="ok" && atVelocity(),"second voice Undo restores the preceding target");
    Check(Status(local.submitSpeech(local.begin(),"redo that",1.))=="ok" && near(point(),originalPoint),"first spoken Redo restores placement");
    Check(Status(Send(local,"redo that"))=="ok" && near(point(),movedPoint),"second voice Redo restores translation");
    Check(h.undo() && near(point(),originalPoint),"Edit Undo of typed move restores the exact point");
    Check(Status(Send(local,"undo"))=="ok" && atVelocity(),"a menu Undo does not relabel an earlier voice entry");
    Check(Status(Send(local,"redo that"))=="ok" && near(point(),originalPoint),"voice Redo after native menu navigation");
    const bool seeds=s.randomizeSeedsOnStart();
    s.setRandomizeSeedsOnStart(!seeds); // genuine manual change, intentionally left inside the settle delay
    const auto boundary=Send(local,"undo");
    Check(Status(boundary)=="blocked" && boundary.value("message").toString().contains("Edit > Undo") &&
          s.randomizeSeedsOnStart()!=seeds && near(point(),originalPoint),"refuse a pending manual edit and name Edit > Undo");
    const auto newMove=send("move it 3 m left","target_translate",{{"frame","car"},{"left_m",3}});
    Check(Status(newMove)=="ok" && near(point(),movedPoint),"voice edit after the manual step");
    Check(Status(Send(local,"undo"))=="ok" && near(point(),originalPoint) && s.randomizeSeedsOnStart()!=seeds,
          "voice Undo restores only its own move");
    Check(Status(Send(local,"undo"))=="blocked" && s.randomizeSeedsOnStart()!=seeds,
          "second voice Undo cannot cross the genuine manual step");
    Check(h.undo() && s.randomizeSeedsOnStart()==seeds,"Edit Undo removes the actual manual step");
    const auto redoBoundary=Send(local,"redo that");
    Check(Status(redoBoundary)=="blocked" && redoBoundary.value("message").toString().contains("Edit > Redo") &&
          s.randomizeSeedsOnStart()==seeds,"voice Redo refuses a real manual redo step");
    Check(h.redo() && s.randomizeSeedsOnStart()!=seeds,"menu Redo reinstates the manual step");
    Check(Status(Send(local,"redo that"))=="ok" && near(point(),movedPoint),"voice Redo resumes at its own step");
    Check(h.undo() && h.undo() && h.undo() && atVelocity() && s.randomizeSeedsOnStart()==seeds,
          "menu returns precisely to baseline");
    v.setTimeMs(0);Check(Until([&]{return v.timeMs()==0;}),"standing start");
    auto velocity=v.carVelocity();velocity.setY(0);Check(velocity.length()<1.f,"test fixture starts below 1m/s");
    auto slow=send("put the target point 5 m in front of the car","point_place",{{"frame","car"},{"ahead_m",5}});
    auto nose=v.carHeading();nose.setY(0);
    Check(Status(slow)=="ok" && near(point(),v.carPosition()+nose.normalized()*5.f) && slow.value("brief").toString().contains("heading"),"slow placement uses horizontal heading and says so");
    if(wasm.isEmpty()||radialModule){
        const auto start=point(),car=v.carPosition();const auto radial=(start-car).normalized();
        h.reset();const auto n=h.recordedSteps();
        auto r=send("move it closer like five meters","target_radial",{{"direction","closer"},{"distance_m",5}});
        const auto after=point();const float d=(after-car).length();
        Check(Status(r)=="ok"&&d>=0.008f&&d<=0.012f&&QVector3D::dotProduct(after-car,radial)>0&&h.recordedSteps()==n+1,
              "an oversized radial step crossed the car or lost its one-step history");
        undo();Check(near(point(),start),"radial Point undo");
    }
    if(radialModule){
        const auto start=point();const auto car=v.carPosition();
        auto r=local.submitSpeech(local.begin(),"move it closer",1.);
        Check(Status(r)=="ok"&&std::abs((point()-car).length()-(start-car).length()+1.f)<.015f,"bare closer changes actual selected point by one metre");
        undo();Check(near(point(),start),"bare closer undone");
        const auto side=Send(local,"a bit to the left");
        Check(Status(side)=="ok"&&std::abs((point()-start).length()-1.f)<.015f,"bare lateral one-metre adjustment");
        undo();Check(near(point(),start),"bare lateral undone");
        for(const auto &[line,expression]: QList<QPair<QString,QString>>{
            {"ensure that the car goes upwards","car.velocity.y > 0"},
            {"condition that the car goes upwards","car.velocity.y > 0"},
            {"the car must be above y 52","car.position.y > 52"},
            {"set the condition of the car to be above y 73 and below x 554","car.position.y > 73\ncar.position.x < 554"},
            {"x greater than or equal to 3","car.position.x >= 3"}}) {
            const QString before=s.conditionScript();
            const auto response=Send(local,line);
            Check(Status(response)=="ok"&&s.conditionScript().simplified()==expression.simplified(),"owner condition not applied exactly");
            undo();Check(s.conditionScript()==before,"owner condition not undone exactly");
        }
    }
    const auto pointBefore=point();const int pointCount=boxes->count();auto pointSteps=h.recordedSteps();
    auto invalid=send("make it 2 m wider","target_resize",{{"mode","add"},{"width_m",2}});
    Check(Status(invalid)=="blocked" && near(point(),pointBefore) && boxes->count()==pointCount && h.recordedSteps()==pointSteps,"point does not acquire a radius or create a box");
    auto boxOnPoint=send("move the box 3 m left","target_translate",{{"frame","car"},{"left_m",3},{"target_kind","box"}});
    Check(Status(boxOnPoint)=="blocked" && near(point(),pointBefore) && h.recordedSteps()==pointSteps,
          "asking to move a box must not move the selected point");
    auto movePoint=send("move the point 2 m up","target_translate",{{"frame","car"},{"up_m",2},{"target_kind","point"}});
    Check(Status(movePoint)=="ok" && near(point(),pointBefore+QVector3D(0,2,0)),
          "moving a named active point adds to the point, not the car");
    v.setTimeMs(500);
    s.setEvaluationTargetId("volume-entry-time");
    const int selected=boxes->addTarget(10,20,30),other=boxes->addTarget(40,50,60);
    boxes->selectTarget(selected);boxes->editTarget(other);
    Check(selected>=0 && other>=0 && boxes->selectedIndex()==selected && boxes->editedIndex()==other,"create two different selected and edited boxes");
    const auto row=[&](int i){return boxes->targets().at(i).toMap();};
    const auto boxBefore=row(selected),otherBefore=row(other);const auto center=boxBefore.value("center").value<QVector3D>();
    const auto count=boxes->count();h.reset();initial=h.recordedSteps();
    auto shifted=send("move it 3 m left","target_translate",{{"frame","car"},{"left_m",3}});
    auto fore=v.carVelocity();fore.setY(0);fore.normalize();
    QVector3D wheelL,wheelR;bool foundL=false,foundR=false;
    for(const auto &entry:v.carEllipsoids()) {
        const auto shape=entry.toMap();const auto wheel=shape.value("wheel",-1).toInt();
        if(wheel==0){wheelL=shape.value("position").value<QVector3D>();foundL=true;}
        if(wheel==1){wheelR=shape.value("position").value<QVector3D>();foundR=true;}
    }
    const auto left=v.carRotation().rotatedVector(wheelL-wheelR).normalized();
    Check(foundL && foundR && left.length()>0.99f,"independent front-left and front-right wheels from replay");

    Check(Status(shifted)=="ok" && h.recordedSteps()==initial+1 && boxes->count()==count &&
          near(row(selected).value("center").value<QVector3D>(),center+3*left) && row(other)==otherBefore,
          "left move must target the search's chosen box, not the trigger being edited");
    undo();Check(near(row(selected).value("center").value<QVector3D>(),center),"undo box translation");
    const auto sz=boxBefore.value("size").value<QVector3D>();
    const int lengthAxis=std::abs(fore.x())>=std::abs(fore.z())?0:2, widthAxis=2-lengthAxis;
    auto bigger=send("make it 2 m wider","target_resize",{{"mode","add"},{"width_m",2}});
    auto expected=sz;expected[widthAxis]+=2;
    Check(Status(bigger)=="ok" && near(row(selected).value("size").value<QVector3D>(),expected) && boxes->count()==count,"wider adds to existing width without creating an object");
    h.undo();Check(near(row(selected).value("size").value<QVector3D>(),sz),"Edit Undo restores size");
    auto resized=send("resize it to 5 by 2","target_resize",{{"mode","set"},{"length_m",5},{"width_m",2}});
    expected=sz;expected[lengthAxis]=5;expected[widthAxis]=2;
    Check(Status(resized)=="ok" && near(row(selected).value("size").value<QVector3D>(),expected),"absolute size preserves unspecified height");
    if(wasm.isEmpty()||radialModule){
        const auto initialBox=row(selected);const auto p=initialBox.value("center").value<QVector3D>();
        const auto ray=(p-v.carPosition()).normalized();
        h.reset();const auto n=h.recordedSteps();
        auto r=send("move it further","target_radial",{{"direction","further"},{"distance_m",1}});
        Check(Status(r)=="ok"&&near(row(selected).value("center").value<QVector3D>(),p+ray)&&
              row(selected).value("size")==initialBox.value("size")&&row(other)==otherBefore&&h.recordedSteps()==n+1,
              "radial box movement did not follow the actual car-to-box ray");
        undo();Check(row(selected)==initialBox,"radial box undo did not restore exact selected box");
    }
    s.setEvaluationTargetId("velocity");h.reset();
    auto wrong=send("move it 3 m left","target_translate",{{"frame","car"},{"left_m",3}});
    Check(Status(wrong)=="blocked" && s.evaluationTargetId()=="velocity" && boxes->count()==count,"plain movement cannot switch from a nonspatial target");
    if (!wasm.isEmpty()) {
        // Exercise the shipping clear-on-release final, not submitSpeech(),
        // which deliberately leaves Review-class settings at the preview card.
        auto speak=[&](const QString &text) {
            return local.speakFinal(local.begin(),text,{QVariantMap{{"text",text},{"score",-1.}}},-1,true,true,false);
        };
        const auto limit=speak("auto restart every 500 attempts");
        Check(Status(limit)=="ok" && s.autoRestartAttemptsEnabled() && s.autoRestartAttempts()=="500" && !s.running(),
              "attempts configure a restart, never start the search");
        const auto timer=speak("turn on auto restart after ten seconds");
        Check(Status(timer)=="ok" && s.autoRestartTimeEnabled() && s.autoRestartDuration()=="00:00:10" &&
              s.autoRestartAttemptsEnabled(),"time-based rule preserves the active attempts rule");
        const auto off=speak("turn off auto restart");
        Check(Status(off)=="ok" && !s.autoRestarts() && !s.running(),"disable all restart rules");
        const auto vague=speak("turn on auto restart");
        Check(Status(vague)!="ok" && !s.autoRestarts(),"an unspecified restart rule never invents a threshold");
        const auto target=speak("set the target to finish thing");
        Check(Status(target)=="ok" && s.evaluationTargetId()=="precise-finish-time","Finish thing goes only to Finish time");
        s.setSearchDeviceIds("cpu");s.setSimulationBackendId("reference");
        const auto no=speak("go to approximate physics");
        Check(Status(no)=="blocked" && s.simulationBackendId()=="reference",
              "approximate search is gone: said, and nothing else is chosen instead");
        s.setSimulationBackendId("optimized-cpu");AppPreferences::Instance().setCpuWorkerCount("2");
        const auto ids=s.searchDeviceIds(),backend=s.simulationBackendId();
        const auto exact=speak("turn off approximate physics");
        Check(Status(exact)=="ok" && s.searchDeviceIds()==ids && s.simulationBackendId()==backend,
              "searches are exact already: nothing changes");
    }
    UseReferenceVoiceUnderstanding();
}

void CheckPost052Voice(const QString &mode, const QString &packs, const QString &replay) {
    using namespace forevertas;
    auto &prefs = AppPreferences::Instance();
    prefs.setPacksDirectory(packs);
    prefs.setCpuWorkerCount(QStringLiteral("1"));
    prefs.setVoiceConfirmConsequences(false);
    Fixture fixture;
    if (mode=="checkpoint") {
        QVariantMap planned;
        QString error;
        bool done=false;
        fixture.tabs().planFileOpen(replay,[&](const QVariantMap &plan,const QString &why) {
            planned=plan;error=why;done=true;
        },false);
        Check(Until([&]{return done;},12000) && error.isEmpty() &&
              fixture.tabs().openPreparedNewTab(planned)>=0,"could not load the real multi-pickup replay and inputs");
    }
    auto &search = fixture.controller();
    auto &race = fixture.viewer();
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&race);
    local.bindHistory(&history);
    search.setSearchAlgorithmId(QString::fromLatin1(kTreeSearchId));
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    search.setRandomizeSeedsOnStart(false);
    search.setSimulationHorizonMs(mode=="checkpoint" ? QStringLiteral("45000") : QStringLiteral("7000"));
    if (mode=="checkpoint") search.setPreviewExtentMs(QStringLiteral("45000"));
    else search.setReplayPath(replay);
    while (!search.modifierPasses().isEmpty()) search.removeModifierPass(0);
    search.addModifierPass(QStringLiteral("input-insertion"));
    search.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("4000"));
    if (mode!="checkpoint") search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    search.setEvaluationTargetId(QString::fromLatin1(kVelocityEvaluationId));
    search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("6000"));
    Check(Until([&]{return race.loaded() && !race.loading() && race.tickCount() > 60;}, 30000), "native replay did not settle");
    history.flush();
    const auto step = [](const char *id, const QJsonObject &args = {}) {
        return QJsonObject{{"capability",id},{"args",args}};
    };
    const auto cmd = [&](const LocalIntent &intent) {
        const auto id = VoiceCapabilityName(intent.action).toLatin1();
        return step(id.constData(), EncodeLocalIntent(intent));
    };
    QJsonObject offered;
    QJsonObject seen;
    QString rejection;
    RegisterLocalVoiceCodec();
    const auto restore = qScopeGuard([]{ UseReferenceVoiceUnderstanding(); });
    SetVoiceUnderstanding([&](const QJsonObject &req) {
        seen = req;
        if (offered.isEmpty()) return AnswerLocalVoiceRequest(req);
        auto answer = offered;
        answer["interface"] = req.value("interface");
        answer["id"] = req.value("id");
        answer["context_revision"] = req.value("context_revision");
        const auto checked = CheckVoiceAnswer(answer, req, req.value("context_revision").toInteger(), AppAnswerRules());
        rejection = checked.problem;
        return checked.ok ? answer : QJsonObject{{"kind","refuse"},{"reason",checked.problem}};
    });
    const auto send = [&](const QJsonArray &steps) {
        offered = QJsonObject{{"kind","program"},{"steps",steps}};
        return Send(local, QStringLiteral("private host test"));
    };
    const auto before = [&] { return search.setup()->values(); };
    const auto starts = [&] { return search.searchSerial(); };

    if (mode == "features") {
        const auto cap = [&](const char *name, const QJsonObject &args) {
            return QJsonArray{step(name, args)};
        };
        const auto tab = fixture.tabs().current()->id();
        const auto serial = starts();
        const auto reject = [&](const QJsonArray &steps) {
            history.flush();
            const auto snapshot = before();
            const auto rev = search.setup()->revision();
            const auto count = history.recordedSteps();
            const auto result = send(steps);
            Check(Status(result) != "ok" && snapshot == before() && count == history.recordedSteps() &&
                  rev == search.setup()->revision() && starts() == serial && !search.running(),
                  "an invalid typed feature wrote settings, registered Undo, or started a search");
        };
        const auto roundTrip = [&](const QJsonArray &steps, const auto &check, bool view = false) {
            history.flush();
            const auto snapshot = before();
            const auto rev = search.setup()->revision();
            const auto count = history.recordedSteps();
            const auto result = send(steps);
            Check(Status(result) == "ok" && rejection.isEmpty(),
                  ("feature dispatch: " + result.value("message").toString() + " / " + rejection).toStdString().c_str());
            const auto next = before();
            Check(check() && history.recordedSteps() == count+1 && !history.voiceStep(tab,true).isEmpty() &&
                  search.setup()->revision()==rev+(view?0:1) && starts()==serial && !search.running(),
                  "not one relevant atomic voice change");
            Check(history.undo() && before()==snapshot && !check(), "Undo did not restore exact prior state");
            Check(history.redo() && before()==next && check(), "Redo did not restore exact edited state");
            Check(history.undo() && before()==snapshot, "final exact restore failed");
        };
        const auto setting = [&](const char *key) { return search.evaluationTargetSettings().value(QLatin1String(key)).toString(); };
        reject(cap("setup.velocity_hold_v1", {{"kind","speed"},{"ticks",17}}));
        reject(cap("setup.velocity_hold_v1", {{"kind","speed"},{"ticks",2.5}}));
        reject(cap("setup.velocity_hold_v1", {{"kind","speed"},{"ticks",2},{"extra",1}}));
        reject({step("setup.velocity_hold_v1", {{"kind","speed"},{"ticks",2}}),cmd(LocalIntent{LocalAction::Start,{}})});
        const auto speed = cap("setup.velocity_hold_v1", {{"kind","speed"},{"ticks",3}});
        roundTrip(speed, [&]{ return setting("holdTicks")=="3"; });
        offered=QJsonObject{{"kind","program"},{"steps",speed}};
        const auto speech=local.speakFinal(local.begin(),QStringLiteral("Hold speed for three ticks"),{},-1,true,true,false);
        Check(Status(speech)=="ok" && setting("holdTicks")=="3" && history.undo(), "speech-final did not dispatch the typed bridge");
        reject(cap("setup.velocity_hold_v1", {{"kind","direction"},{"ticks",4}})); // the direction is checked at one tick

        const auto pass1 = search.modifierPasses().at(0);
        search.addModifierPass(QStringLiteral("input-insertion"));
        const auto pass2 = [&]{ return search.modifierPasses().at(1).toMap().value("settings").toMap(); };
        reject(cap("setup.steering_hold_v1",{{"pass_number",2}}));
        reject(cap("setup.steering_hold_v1",{{"pass_number",2},{"minimum_ms",70},{"maximum_ms",30}}));
        reject(cap("setup.steering_hold_v1",{{"pass_number",2},{"minimum_ms",31},{"maximum_ms",50}}));
        reject(cap("setup.steering_hold_v1",{{"pass_number",3},{"maximum_ms",50}}));
        roundTrip(cap("setup.steering_hold_v1",{{"pass_number",2},{"minimum_ms",30},{"maximum_ms",50}}),
            [&]{return search.modifierPasses().at(0)==pass1 && pass2().value("steerMinHoldMs")=="30" &&
                       pass2().value("steerMaxHoldMs")=="50";});
        roundTrip(cap("setup.steering_hold_v1",{{"pass_number",2},{"maximum_ms",50}}),
            [&]{return search.modifierPasses().at(0)==pass1 && pass2().value("steerMinHoldMs")=="0" &&
                       pass2().value("steerMaxHoldMs")=="50";});
        reject(cap("setup.keyboard_steering_v1",{{"pass_number",2},{"directions",3}})); // not a setting of this version

        {
            QQuickWindow guide;
            local.watchGuidedInput(&guide);
            const auto unwatch=qScopeGuard([&]{local.watchGuidedInput(nullptr);});
            offered=QJsonObject{{"kind","program"},{"steps",
                cap("setup.steering_hold_v1",{{"pass_number",2},{"minimum_ms",30},{"maximum_ms",50}})}};
            const auto snapshot=before();
            auto prepare=[&]{return local.submitPresented(local.begin(),QStringLiteral("private host test"));};
            auto prepared=prepare();
            const auto visits=prepared.value("data").toMap().value("steps").toList();
            Check(Status(prepared)=="prepared" && visits.size()==1 &&
                  visits.first().toMap().value("pass_number").toInt()==2 && before()==snapshot,
                  "the prepared steering guide did not name the intended pass, or wrote early");
            Check(Status(local.finishGuided(Ticket(prepared)))!="ok" && before()==snapshot,
                  "the guided transaction ran before cursor arrival");
            prepared=prepare();
            const auto ticket=Ticket(prepared);
            Check(Status(prepared)=="prepared" && local.markGuidedArrival(ticket,QStringLiteral("voice.program"),1) &&
                  Status(local.finishGuided(ticket))=="ok" && pass2().value("steerMinHoldMs")=="30" &&
                  search.modifierPasses().at(0)==pass1 && history.undo() && before()==snapshot,
                  "the arrived native guide did not apply one exact row edit");
        }
        // Entry time + speed: the app writes the script; target and script are one step.
        const auto entry = [&](const char *weight, const QString &trigger) {
            const auto script = setting("script");
            return search.evaluationTargetId() == QLatin1String(kScriptedTargetEvaluationId) &&
                   script.startsWith(QStringLiteral("#: Entry time + speed\n")) &&
                   script.contains(QStringLiteral("\nlet speed_weight = ") + QLatin1String(weight) + u'\n') &&
                   script.contains(QStringLiteral("\nlet trigger = ") + trigger + u'\n');
        };
        const auto chosenName = [&](const char *kind) {
            // (the box or shape its target uses: the one chosen in the Target panel)
            const QVariantList items = QLatin1String(kind) == QLatin1String("box") ? search.cuboidTargets()->targets()
                                                                                    : search.customVolumeTargets()->targets();
            for (const auto &item : items)
                if (item.toMap().value("selected").toBool())
                    return QString::fromStdString(forevertas::ConditionTriggerName(
                            item.toMap().value("name").toString().toStdString()));
            return QString();
        };
        const auto weight = cap("setup.trigger_weight_v1",{{"speed_percent",35}});
        reject(cap("setup.trigger_weight_v1",{{"speed_percent",101}}));
        Check(!chosenName("box").isEmpty() && !chosenName("shape").isEmpty(), "the map has no box or no shape to enter");
        roundTrip(weight,[&]{return entry("0.35", chosenName("box"));}); // from any target
        search.setEvaluationTargetId(QString::fromLatin1(kVolumeEntryEvaluationId));
        roundTrip(weight,[&]{return entry("0.35", chosenName("box"));});
        search.setEvaluationTargetId(QString::fromLatin1(kCustomVolumeEntryEvaluationId));
        roundTrip(weight,[&]{return entry("0.35", chosenName("shape"));});
        // Already the target: only the weight changes, its box or shape stays.
        Check(Status(send(weight)) == "ok" && entry("0.35", chosenName("shape")), "the entry target was not set");
        roundTrip(cap("setup.trigger_weight_v1",{{"speed_percent",100}}),[&]{return entry("1", chosenName("shape"));});
        search.setEvaluationTargetId(QString::fromLatin1(kPoseTargetEvaluationId));
        reject(cap("setup.pose_secondary_v1",{{"goal","point"}})); // speed and time only
        roundTrip(cap("setup.pose_secondary_v1",{{"goal","time"}}),
            [&]{return setting("secondaryEnabled")=="true" && setting("secondaryMode")=="time";});
        roundTrip(cap("setup.pose_secondary_v1",{{"goal","speed"}}),
            [&]{return setting("secondaryEnabled")=="true" && setting("secondaryMode")=="speed";});

        reject(cap("setup.bazooka_target_v1",{{"kind","forwards"}})); // not a setting of this version
        history.reset();

        search.setConditionScript(QStringLiteral("car.y < 999"));
        const auto box = search.cuboidTargets()->addTarget(1,2,3);
        Check(box >= 0 && search.cuboidTargets()->setName(box,QStringLiteral("Side box")), "box could not be named");
        reject(cap("setup.anti_trigger_v1",{{"box_number",box+1},{"from_ms",100},{"to_ms",7010}}));
        reject(cap("setup.anti_trigger_v1",{{"box_number",box+1},{"from_ms",105},{"to_ms",300}}));
        reject(cap("setup.anti_trigger_v1",{{"box_number",129},{"from_ms",100},{"to_ms",300}}));
        roundTrip(cap("setup.anti_trigger_v1",{{"box_number",box+1},{"from_ms",100},{"to_ms",300}}),
            [&]{return search.conditionScript().startsWith(QLatin1String("car.y < 999\nalways 0.10-0.30: ")) &&
                       search.conditionScript().contains(QLatin1String("Side box")) &&
                       search.conditionRules()==QLatin1String("car.y < 999") && search.antiTriggers().size()==1;});
        reject(cap("setup.last_improvement_condition_v1",{{"expr","car.y > last_improvement.x"}}));
        if (forevertas::release_search::kLastImprovementCar)
            roundTrip(cap("setup.last_improvement_condition_v1",{{"expr","car.y > last_improvement.y"}}),
                [&]{return search.conditionScript()==QLatin1String("car.y < 999\ncar.y > last_improvement.y");});
        else
            reject(cap("setup.last_improvement_condition_v1",{{"expr","car.y > last_improvement.y"}}));
        history.flush();
        const auto trail=cap("setup.trajectory_tail_v1",{{"tail_ms",2500}});
        reject(cap("setup.trajectory_tail_v1",{{"tail_ms",120001}}));
        roundTrip(trail,[&]{return prefs.trajectoryTailMs()==2500;},true);
        offered=QJsonObject{{"kind","program"},{"steps",trail}};
        const auto oldTicket=local.begin();
        prefs.setTrajectoryTailMs(700);
        const auto staleTrail=local.submit(oldTicket,QStringLiteral("private host test"));
        Check(Status(staleTrail)!="ok" && prefs.trajectoryTailMs()==700, "late voice overwrote the newly chosen trail duration");
        Check(Status(send(trail))=="ok","trail setup did not run");
        prefs.setTrajectoryTailMs(900);
        Check(!history.undo() && prefs.trajectoryTailMs()==900,"undo overwrote a newer manual graphics setting");
        history.reset(); // discard the deliberately stale edit, keep all current settings

        const auto offset=cap("setup.comparison_offset_v1",{{"offset_ms",-120}});
        const auto shift=[&](qint64 delta) {
            return cap("setup.comparison_shift_v1",{{"delta_ms",delta}});
        };
        const auto rejectShift=[&](const QJsonArray &steps) {
            const auto prior=race.comparisonOffsetMs();
            reject(steps);
            Check(race.comparisonOffsetMs()==prior,"a refused shift changed the visible comparison offset");
        };
        reject(offset);
        rejectShift(shift(150));
        race.loadComparison(replay);
        Check(Until([&]{return race.localSettledComparisonSerial().has_value();},18000),"comparison replay not ready");
        roundTrip(offset,[&]{return race.comparisonOffsetMs()==-120;},true);
        race.setComparisonOffsetMs(40);
        roundTrip(shift(150),[&]{return race.comparisonOffsetMs()==190;},true);
        roundTrip(shift(-150),[&]{return race.comparisonOffsetMs()==-110;},true);
        Check(race.comparisonOffsetMs()==40,"relative Undo did not restore the original nonzero offset");
        {
            const auto count=history.recordedSteps();
            Check(Status(send(shift(0)))=="ok" && race.comparisonOffsetMs()==40 &&
                  history.recordedSteps()==count,"zero shift unexpectedly created an Undo step");
        }
        rejectShift(cap("setup.comparison_shift_v1",{{"delta_ms",0.5}}));
        rejectShift(cap("setup.comparison_shift_v1",{{"offset_ms",150}}));
        rejectShift(cap("setup.comparison_shift_v1",{{"delta_ms",150},{"offset_ms",40}}));
        rejectShift({shift(150).first(),cmd(LocalIntent{LocalAction::Start,{}})});
        const auto limit=race.comparisonOffsetLimitMs();
        race.setComparisonOffsetMs(limit-30);
        roundTrip(shift(30),[&]{return race.comparisonOffsetMs()==limit;},true);
        rejectShift(shift(31)); // no silent clamp
        race.setComparisonOffsetMs(-limit+30);
        roundTrip(shift(-30),[&]{return race.comparisonOffsetMs()==-limit;},true);
        rejectShift(shift(-31));
        race.setComparisonOffsetMs(40);
        {
            offered=QJsonObject{{"kind","program"},{"steps",shift(150)}};
            const auto ticket=local.begin();
            race.setComparisonOffsetMs(50);
            history.flush();
            const auto count=history.recordedSteps();
            const auto stale=local.submit(ticket,QStringLiteral("private host test"));
            Check(Status(stale)!="ok" && rejection.isEmpty() && race.comparisonOffsetMs()==50 &&
                  history.recordedSteps()==count,"late shift applied to an offset edited after speech began");
        }
        {
            QQuickWindow guide;
            local.watchGuidedInput(&guide);
            const auto unwatch=qScopeGuard([&]{local.watchGuidedInput(nullptr);});
            offered=QJsonObject{{"kind","program"},{"steps",shift(120)}};
            const auto prepared=local.submitPresented(local.begin(),QStringLiteral("private host test"));
            const auto visits=prepared.value("data").toMap().value("steps").toList();
            Check(Status(prepared)=="prepared" && visits.size()==1 &&
                  visits.first().toMap().value("key")=="comparison_offset_v1" && race.comparisonOffsetMs()==50,
                  "shift did not guide through the live comparison offset control without writing early");
            const auto ticket=Ticket(prepared);
            Check(local.markGuidedArrival(ticket,QStringLiteral("voice.program"),1) &&
                  Status(local.finishGuided(ticket))=="ok" && race.comparisonOffsetMs()==170 &&
                  history.undo() && race.comparisonOffsetMs()==50,"arrived shift did not use the same Undo path");
        }
        {
            offered=QJsonObject{{"kind","program"},{"steps",shift(150)}};
            const auto serial=race.localSettledComparisonSerial();
            const auto ticket=local.begin();
            race.loadComparison(replay);
            Check(Until([&]{const auto now=race.localSettledComparisonSerial();return now && now!=serial;},18000),
                  "replacement comparison replay did not settle");
            const auto stale=local.submit(ticket,QStringLiteral("private host test"));
            Check(Status(stale)!="ok" && rejection.isEmpty() && race.comparisonOffsetMs()==0,
                  "late relative edit applied to a replacement comparison");
        }
        Check(Status(send(shift(-80)))=="ok" && race.comparisonOffsetMs()==-80,"relative shift did not run");
        race.setComparisonOffsetMs(25);
        Check(!history.undo() && race.comparisonOffsetMs()==25,"Undo overwrote a newer manual comparison shift");
        history.reset(); // only discard the deliberately stale Undo; preserve the active offset
        const auto previousComparison=race.localSettledComparisonSerial();
        offered=QJsonObject{{"kind","program"},{"steps",offset}};
        const auto comparisonTicket=local.begin();
        race.loadComparison(replay);
        Check(Until([&]{
            const auto current=race.localSettledComparisonSerial();
            return current && current!=previousComparison;
        },18000),"new comparison replay not ready");
        const auto staleOffset=local.submit(comparisonTicket,QStringLiteral("private host test"));
        Check(Status(staleOffset)!="ok" && race.comparisonOffsetMs()==0,"late voice offset applied to a different replay");
        Check(Status(send(offset))=="ok" && race.comparisonOffsetMs()==-120,"comparison offset not applied");
        race.setComparisonOffsetMs(40);
        Check(!history.undo() && race.comparisonOffsetMs()==40,"undo overwrote a newer manual comparison offset");
        // Start draws new random seeds. That is no edit: Undo goes to the last real one and leaves the seeds alone.
        {
            auto &prefs = AppPreferences::Instance();
            const bool clear = prefs.voiceRunClearCommands();
            prefs.setVoiceRunClearCommands(true);
            const auto algorithm = search.searchAlgorithmId();
            search.setSearchAlgorithmId(QString::fromLatin1(kBasicBruteForceSearchId));
            search.setRandomizeSeedsOnStart(true);
            history.reset();
            const auto back = qScopeGuard([&] {
                prefs.setVoiceRunClearCommands(clear);
                search.setSearchAlgorithmId(algorithm);
                search.setRandomizeSeedsOnStart(false);
                history.reset();
            });
            const auto seeds = [&] {
                QStringList all;
                for (const auto &pass : search.modifierPasses())
                    all << pass.toMap().value("settings").toMap().value("seed").toString();
                return all;
            };
            const auto searchOnce = [&] {
                const auto was = seeds();
                const auto script = search.baseInputScript();
                history.flush();
                const auto steps = history.recordedSteps();
                search.startSearch();
                Check(search.running(), ("no search: " + search.validationMessage()).toStdString().c_str());
                search.stopSearch();
                Check(Until([&] { return !search.running() && !search.stopping(); }), "the search did not stop");
                history.flush();
                Check(seeds() != was && search.baseInputScript() == script, "Start drew no new seeds, or the base changed");
                Check(history.recordedSteps() == steps, "Start with new random seeds made an undo step");
                return seeds();
            };
            const auto undoThat = [&] { return Status(send({cmd(LocalIntent{LocalAction::UndoVoiceEdit,{}})})); };
            Check(search.randomizeSeedsOnStart() && search.localBasicBuildOnBest().has_value(), "seed fixture incomplete");
            // The build-on-best switch, said (off during these searches: the base stays as it is).
            const auto best = search.localBasicBuildOnBest();
            if (!best->enabled) { search.setSearchAlgorithmSetting("autoPromoteBest", "true"); history.flush(); }
            const auto off = [&] { LocalIntent intent{LocalAction::BuildOnBest,{}}; intent.integer = 0; return send({cmd(intent)}); };
            const auto turned = off();
            Check(Status(turned) == "ok" && !search.localBasicBuildOnBest()->enabled,
                  ("build on best did not turn off: " + turned.value("message").toString()).toStdString().c_str());
            auto drawn = searchOnce();
            Check(undoThat() == "ok" && search.localBasicBuildOnBest()->enabled && seeds() == drawn,
                  "'undo that' after a search did not take build-on-best back");
            Check(Status(off()) == "ok", "build on best did not turn off again");
            // By hand, then Ctrl+Z and Redo.
            const auto conditions = search.conditionScript();
            search.setConditionScript(QStringLiteral("car.velocity.y > -100000"));
            history.flush();
            drawn = searchOnce();
            Check(history.undo() && search.conditionScript() == conditions && seeds() == drawn,
                  "Undo after a search did not take the last edit back");
            Check(history.redo() && search.conditionScript() != conditions && seeds() == drawn, "Redo after a search is gone");
            Check(history.undo(), "second undo");
            // Undone, then a search: Redo is still there.
            drawn = searchOnce();
            Check(history.canRedo() && history.redo() && search.conditionScript() != conditions && seeds() == drawn,
                  "a search cut Redo off");
            Check(history.undo(), "third undo");
            // A pass setting said (its step keeps the whole stored list) and a pass removed (the list is another one).
            const auto heldBefore = pass2();
            Check(Status(send(cap("setup.steering_hold_v1",{{"pass_number",2},{"maximum_ms",70}}))) == "ok" &&
                  pass2().value("steerMaxHoldMs") == "70", "the pass setting did not apply");
            drawn = searchOnce();
            Check(undoThat() == "ok" && pass2().value("steerMaxHoldMs") == heldBefore.value("steerMaxHoldMs") &&
                  seeds() == drawn, "'undo that' after a search did not take the pass setting back");
            const auto removedSeed = seeds().at(0);
            search.removeModifierPass(0);
            history.flush();
            drawn = searchOnce();
            Check(history.undo() && seeds() == QStringList{removedSeed} + drawn, "Undo gave the wrong passes new seeds");
            // An edit of the seed itself is undone.
            const auto own = seeds();
            search.setModifierPassSetting(0, "seed", "7");
            history.flush();
            drawn = searchOnce();
            Check(history.undo() && seeds().at(0) == own.at(0) && seeds().mid(1) == drawn.mid(1),
                  "a seed typed in was not undone");
            // Never while a search runs.
            const auto setup = before();
            search.startSearch();
            Check(search.running(), ("no search: " + search.validationMessage()).toStdString().c_str());
            const auto running = before();
            const auto refused = send(cap("setup.race_goal_v1", {{"goal","stunt-points"}}));
            const auto offeredThen = seen.value("context").toObject().value("race_goal_choices_v1").toObject();
            Check(Status(refused) != "ok" && before() == running && !offeredThen.value("editable").toBool(true),
                  "a target request changed a running search");
            search.stopSearch();
            Check(Until([&] { return !search.running() && !search.stopping(); }), "the search did not stop");
            Check(setup.value("selection/evaluationTarget") == before().value("selection/evaluationTarget"),
                  "the target changed with a search");
        }
        return;
    }
    if (mode == "checkpoint") {
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        race.setSelectedRunId(QStringLiteral("preview"));
        const auto script=search.baseInputScript();
        Check(!script.isEmpty() && Until([&]{return race.localSettledInputPreviewSerial(script).has_value();},18000),
              "recorded input preview did not settle");
        const auto first=ResolveLocalPlanCheckpoint({PlanCheckpointKind::Ordinal,1},race.localReplayEventSnapshot());
        Check(first && *first>500 && *first<=45000,"need an actual checkpoint on the loaded replay");
        Check(!ResolveLocalPlanCheckpoint({},race.localReplayEventSnapshot()),"need a genuinely ambiguous bare checkpoint");
        LocalSearchPlan plan{{PlanCheckpointKind::Ordinal,1},500,std::nullopt,2,20,true};
        const auto cap="search.apply_plan_if_basic_v1";
        const auto stepFor=[&](const LocalSearchPlan &p){return step(cap,EncodeLocalSearchPlan(p));};
        const auto serial=starts();
        const auto tree=before();
        const auto clock=race.timeMs();
        LocalSearchPlan unspecified=plan;
        unspecified.checkpoint={};
        const auto ambiguous=send({stepFor(unspecified)});
        Check(Status(ambiguous)=="clarify" && ambiguous.value("message").toString().startsWith("Which checkpoint?") &&
              before()==tree && starts()==serial && race.timeMs()==clock && !search.running(),
              "checkpoint ambiguity did not precede the strategy question");
        const auto needBasic=send({stepFor(plan)});
        Check(Status(needBasic)=="clarify" && needBasic.value("message").toString().contains("Basic brute force") &&
              before()==tree && starts()==serial && race.timeMs()==clock && !search.running(),
              "implicit Basic changed the live Tree setup or did not ask");
        const auto no=Send(local,QStringLiteral("yes"));
        Check(Status(no)!="accepted" && before()==tree && starts()==serial,"unbound yes was accepted");
        auto injected=EncodeLocalSearchPlan(plan);
        injected["keepBasicStrategy"]=false;
        const auto bad=send({step(cap,injected)});
        Check(Status(bad)!="accepted" && !rejection.isEmpty() && before()==tree &&
              starts()==serial,"module supplied a now-unchecked guard flag");
        search.setSearchAlgorithmId(QString::fromLatin1(kBasicBruteForceSearchId));
        QString why;
        const auto prepared=search.prepareLocalSpeedSearch(plan,*first,why);
        Check(prepared.has_value(), ("could not prepare exact Basic: "+why).toStdString().c_str());
        search.setSearchAlgorithmId(QString::fromLatin1(kTreeSearchId));
        const auto changed=before();
        Check(!search.startLocalSpeedSearch(*prepared,why) && before()==changed && starts()==serial && !search.running(),
              "a previously Basic plan changed a newer Tree strategy");
        search.setSearchAlgorithmId(QString::fromLatin1(kBasicBruteForceSearchId));
        history.flush();
        const auto settings=search.searchAlgorithmSettings();
        const auto steps=history.recordedSteps();
        const auto run=send({stepFor(plan)});
        const bool ran=search.running();
        const auto devices=search.runningDeviceIds();
        const auto serialAfter=starts();
        const bool correctTime=(race.timeMs()==*first);
        if (ran) search.stopSearch();
        Check(Until([&]{return !search.running();},15000),"could not stop owned test search");
        Check(Status(run)=="accepted" && ran && serialAfter!=serial && devices==QStringList{"cpu"} &&
              search.simulationBackendId()==QStringLiteral("optimized-cpu") &&
              search.searchAlgorithmId()==QString::fromLatin1(kBasicBruteForceSearchId) &&
              search.searchAlgorithmSettings()==settings && correctTime &&
              history.recordedSteps()==steps+1,
              ("matching Basic should start once without a strategy question: "+run.value("message").toString()).toStdString().c_str());
        return;
    }
    if (mode == "gpu") {
        const auto revision = search.setup()->revision();
        const auto snap = before();
        const auto serial = starts();
        const auto response = send({step("setup.gpu_basic_v1", {{"backend","cuda"}})});
        const auto gpu = seen.value("context").toObject().value("local_gpu_setter_v1").toObject();
        Check(gpu.value("available").isArray() && gpu.value("available").toArray().isEmpty() &&
              gpu.value("selected").isNull() && gpu.value("editable").toBool(),
              "GPU setter readiness is missing or misleading in the real CPU-only request");
        Check(rejection.isEmpty() && Status(response) == "blocked" && response.value("message").toString().contains("isn't available") &&
              revision == search.setup()->revision() && snap == before() && serial == starts(),
              "unavailable CUDA changed settings or was not checked by the host");
        search.setSearchDeviceIds(QStringLiteral("hip")); // schema state only: the app has no HIP module/device
        offered = {};
        (void)Send(local, QStringLiteral("status"));
        const auto context = seen.value("context").toObject();
        Check(context.value("local_gpu_setter_v1").toObject().value("selected").isNull() &&
              !context.contains("selected_local_gpu_v1"), "stale selected HIP was advertised as ready");
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        const auto updated = before();
        const auto unsafe = send({step("setup.gpu_basic_v1", {{"backend","cpu"}})});
        Check(Status(unsafe) != "ok" && !rejection.isEmpty() && before() == updated, "GPU cap accepted an untyped device");
        const auto mixed = send({step("setup.gpu_basic_v1", {{"backend","hip"}}), cmd(LocalIntent{LocalAction::Start,{}})});
        Check(Status(mixed) == "blocked" && !search.running() && starts() == serial && before() == updated,
              "GPU configuration combined with a Start");
        return;
    }
    const auto basicStart = QJsonArray{step("setup.basic_start_v1"), cmd(LocalIntent{LocalAction::Start,{}})};
    const auto distance = [&](int t, bool basic) {
        return step("setup.distance_to_finish_configure_v1", {{"at_ms",t},{"basic",basic}});
    };
    if (mode == "finish") {
        search.setEvaluationTargetId(QString::fromLatin1(kDistanceTargetEvaluationId));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
        search.setEvaluationTargetSetting(QStringLiteral("checkpointIndex"), QStringLiteral("0"));
        search.setEvaluationTargetId(QString::fromLatin1(kVelocityEvaluationId));
        history.flush();
        const auto serial = starts();
        const auto snap = before();
        const auto steps = history.recordedSteps();
        const auto offTick = send({distance(6051, false)});
        Check(Status(offTick) != "ok" && before() == snap && starts() == serial, "off-tick target changed anything");
        const auto late = send({distance(7010, false)});
        Check(Status(late) != "ok" && before() == snap && starts() == serial, "out-of-horizon target changed anything");
        const auto noStart = send({distance(6050, false),cmd(LocalIntent{LocalAction::Start,{}})});
        Check(Status(noStart) == "blocked" && before() == snap && starts() == serial && !search.running(),
              "configure-only finish distance accepted a Start");
        const auto r = send({distance(6050, false)});
        const auto v = search.evaluationTargetSettings();
        const auto preview = search.previewRequest();
        Check(Status(r) == "ok" && rejection.isEmpty() && search.evaluationTargetId() == QString::fromLatin1(kDistanceTargetEvaluationId) &&
              v.value("eventType") == "finish" && v.value("minTimeMs") == "6050" && v.value("maxTimeMs") == "6050" &&
              v.value("maxTimeMode") == "fixed" && v.value("checkpointIndex") == "1" &&
              preview && preview->evaluationTarget.settings.at("maxTimeMs") == "6050" &&
              v.value("lap").toString().toInt() > 0 && search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId) &&
              history.recordedSteps() == steps + 1 && starts() == serial && !search.running(),
              ("exact setup-only finish distance failed: " + r.value("message").toString()).toStdString().c_str());
        history.undo();
        Check(search.evaluationTargetId() == QString::fromLatin1(kVelocityEvaluationId) && starts() == serial,
              "one Undo did not restore the former target");
        const auto r2 = send({distance(6060, true)});
        Check(Status(r2) == "ok" && search.searchAlgorithmId() == QString::fromLatin1(kBasicBruteForceSearchId) &&
              search.evaluationTargetSettings().value("minTimeMs") == "6060" && starts() == serial && !search.running(),
              "explicit Basic-and-finish configuration launched or ignored Basic");
        return;
    }
    if (mode == "start") {
        const auto serial = starts();
        auto snap = before();
        auto rev = search.setup()->revision();
        const auto noStart = send({step("setup.basic_start_v1")});
        Check(Status(noStart) != "ok" && !search.running() && starts() == serial && before() == snap &&
              search.setup()->revision() == rev, "Basic+Start accepted an incomplete shape");
        const auto wrong = send({step("setup.basic_start_v1"),cmd(LocalIntent{LocalAction::Stop,{}})});
        Check(Status(wrong) != "ok" && starts() == serial && before() == snap, "Basic+Start accepted a different command");
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("50"));
        history.flush();
        snap = before(); rev = search.setup()->revision();
        const auto oldHistory = history.recordedSteps();
        const auto blocked = send(basicStart);
        Check(Status(blocked) == "blocked" && !search.running() && starts() == serial && before() == snap &&
              search.setup()->revision() == rev && history.recordedSteps() == oldHistory,
              "rejected launch wrote a strategy, settings, or Undo");
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("6000"));
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        history.flush();
        Check(search.canStart(), ("CPU fixture invalid: " + search.validationMessage()).toStdString().c_str());
        prefs.setVoiceConfirmConsequences(true);
        snap = before();
        const auto review = send(basicStart);
        Check(Status(review) == "review" && starts() == serial && before() == snap && !search.running(),
              "consequence preference did not preserve the unmodified setup before approval");
        search.setSimulationHorizonMs(QStringLiteral("7010"));
        const auto stale = local.confirm(Ticket(review));
        Check(Status(stale) == "stale" && starts() == serial && search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId),
              "approval changed or started a stale setup");
        prefs.setVoiceConfirmConsequences(false);
        history.flush();
        const auto steps = history.recordedSteps();
        const auto r = send(basicStart);
        const auto started = search.running();
        const auto startedSerial = starts();
        const auto used = search.runningDeviceIds();
        search.stopSearch();
        Check(Until([&]{return !search.running();}, 15000), "could not stop bounded native fixture");
        Check(Status(r) == "accepted" && started && startedSerial != serial && used == QStringList{"cpu"} &&
              search.searchAlgorithmId() == QString::fromLatin1(kBasicBruteForceSearchId) &&
              history.recordedSteps() == steps + 1, ("native Basic CPU launch failed: " + r.value("message").toString()).toStdString().c_str());
        return;
    }
    Check(mode == "card", "unknown post-0.5.2 test lane");
    const auto prepare = [&] {
        QJsonArray options;
        for (const auto &id : {QString::fromLatin1(kBasicBruteForceSearchId), QString::fromLatin1(kTreeSearchId)}) {
            const LocalIntent i{LocalAction::SetStrategy,id};
            options << QJsonObject{{"label",id},{"bound",EncodeLocalIntent(i)},{"steps",QJsonArray{cmd(i)}},{"numbers",QJsonArray{}}};
        }
        offered = {{"kind","clarify"},{"question","Which strategy?"},{"question_id","test-card"},
                   {"status_hint","choices"},{"options",options},{"allow_default",true}};
        auto card = local.offerSpeechAlternatives(local.begin(),{}, {},false);
        Check(Status(card) == "choices" && card.value("choices").toList().size() == 2, "card fixture missing");
        offered = {}; // deliberately let the original top-1 reference decoder reply
        return card.value("offer").toString();
    };
    const auto spoken = [&](const QString &card, const QString &text, const QVariantList &rows) {
        const auto reply = local.beginAlternativeReply(card);
        Check(!reply.isEmpty(), "card reply ticket missing");
        QVariantMap result;
        const auto signature = QMetaObject::normalizedSignature("answerAlternativeFinal(QString,QString,QString,QVariantList,double,bool,bool)");
        if (local.metaObject()->indexOfMethod(signature.constData()) < 0)
            return local.answerNativeAlternative(card,reply,text,false); // the RC4 QML behavior
        Check(QMetaObject::invokeMethod(&local, "answerAlternativeFinal", Q_RETURN_ARG(QVariantMap,result),
              Q_ARG(QString,card),Q_ARG(QString,reply),Q_ARG(QString,text),Q_ARG(QVariantList,rows),
              Q_ARG(double,-1.),Q_ARG(bool,true),Q_ARG(bool,false)), "final-reply route not invokable by QML");
        return result;
    };
    const auto readings = [](const char *a, const char *b, double score = -1.5) -> QVariantList {
        return {QVariantMap{{"text",a},{"score",-1.}}, QVariantMap{{"text",b},{"score",score}}};
    };
    prefs.setVoiceRunClearCommands(true);
    auto card = prepare();
    const auto old = before();
    auto conflicted = spoken(card, "first", readings("first","second"));
    Check(Status(conflicted) == "unrelated" && before() == old &&
          seen.value("context").toObject().value("choice_reply_readings_v1").toBool() &&
          seen.value("alternatives").toArray().size() == 2 &&
          seen.value("alternatives").toArray()[1].toObject().value("text") == "second",
          "conflicting card reply dispatched top-1 or failed to pass its own alternatives");
    auto no = spoken(card, "cancel", readings("cancel","first"));
    Check(Status(no) == "unrelated" && before() == old, "ambiguous cancel dismissed the card");
    auto good = spoken(card, "first", readings("first","option one"));
    Check(Status(good) == "ok" && search.searchAlgorithmId() == QString::fromLatin1(kBasicBruteForceSearchId),
          "agreeing alternative spellings did not pick the displayed option");
    card = prepare();
    good = spoken(card, "second", readings("second","first",-5.1));
    Check(Status(good) == "ok" && search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId),
          "low-ranked unrelated choice won over the matching final");
    card = prepare();
    no = spoken(card, "cancel", readings("cancel","no"));
    Check(Status(no) == "cancelled" && search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId),
          "unanimous cancel failed or wrote an edit");
}

void CheckVoiceProgram(const QString &packs, const QString &replay) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    search.setReplayPath(replay);
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    search.setSimulationHorizonMs(QStringLiteral("8000"));
    search.setEvaluationTargetId(QStringLiteral("velocity"));
    search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
    search.setConditionScript(QString());
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() > 60; }), "map did not load");
    viewer.setTimeMs(500);
    Check(Until([&] { return viewer.timeMs() == 500; }), "could not show 0.5 s");
    auto *boxes = search.cuboidTargets();
    Check(boxes, "no box targets");
    const int boxesBefore = boxes->count();
    const auto setupBefore = search.setup()->values();
    const auto passesBefore = search.modifierPasses();
    // EditHistory restores a factory default as an explicit stored value
    // (as Ctrl+Z after a manual change does): compare what the setup means.
    const auto sameSetup = [&] {
        auto now = search.setup()->values();
        for (const auto &key : now.keys())
            if (!setupBefore.contains(key) && (now.value(key).toString().isEmpty() ||
                (key.startsWith(QStringLiteral("selection/")) && now.value(key).toString() == search.evaluationTargetId())))
                now.remove(key);
        return now == setupBefore;
    };
    for (const auto &bad : {QStringLiteral("set a box target 5 m to the left of the car"),
                            QStringLiteral("set a box target 5 m in front of the moon"),
                            QStringLiteral("set a box target, um, 5 m in front of the car, no wait, forget it"),
                            // The box is placed in the request's undo step, then the refused
                            // command (no search is running) takes the whole request back.
                            QStringLiteral("set a box target 5 m in front of the car, 5 by 2, and stop the search")}) {
        const auto r = Send(local, bad);
        Check(Status(r) != "ok" && sameSetup() && search.evaluationTargetId() == QLatin1String("velocity") &&
              boxes->count() == boxesBefore,
              "a refused program changed the setup");
    }
    // A box left or right of the car: the program runner refuses it with its own words (the app's
    // answer check lets the program through to it, so the user hears the same thing as before).
    {
        QFile list(QStringLiteral(FOREVERTAS_TEST_DATA_DIR "/voice_box_left_right.txt"));
        Check(list.open(QIODevice::ReadOnly), "no left/right box texts");
        forevertas::app::RegisterLocalVoiceCodec();
        int n = 0;
        for (const auto &line : list.readAll().split('\n')) {
            const QString text = QString::fromUtf8(line).trimmed();
            if (text.isEmpty()) continue;
            ++n;
            const QJsonObject request{{"interface", 1}, {"id", "lr"}, {"context_revision", 1}, {"final", true},
                                      {"mode", "typed"}, {"transcript", text}, {"context", QJsonObject{}}};
            const auto check = forevertas::app::CheckVoiceAnswer(forevertas::app::AnswerLocalVoiceRequest(request), request, 1,
                                                                 forevertas::app::AppAnswerRules());
            Check(check.ok, ("the answer check refuses a left/right box: " + check.problem + " | " + text).toStdString().c_str());
            const auto r = Send(local, text);
            Check(Status(r) == "blocked" && r.value("message").toString() ==
                      QStringLiteral("Say where the box goes in front of, behind, above or below the car. Nothing changed.") &&
                      sameSetup() && boxes->count() == boxesBefore,
                  ("a left/right box did not get the program runner's answer: " + r.value("message").toString() + " | " + text).toStdString().c_str());
        }
        Check(n == 60, "not the 60 left/right box texts");
    }
    // Setup steps run before views and before the changing command. A request whose spoken order means something else
    // is refused whole: the box would go to the old position, the edit to the tab being left, the new condition
    // would be cleared with the old ones.
    {
        search.setConditionScript(QStringLiteral("car.position.y > 1"));
        const auto setup = search.setup()->values();
        const auto passes = search.modifierPasses();
        const int tabs = fixture.tabs().count(), tab = fixture.tabs().currentIndex();
        const auto time = viewer.timeMs();
        const auto untouched = [&] {
            return search.setup()->values() == setup && search.modifierPasses() == passes && boxes->count() == boxesBefore &&
                   fixture.tabs().count() == tabs && fixture.tabs().currentIndex() == tab && viewer.timeMs() == time && !search.running();
        };
        for (const auto &reordered : {QStringLiteral("go to 0.3 seconds, then set a box target 5 m in front of the car, 5 by 2"),
                                      QStringLiteral("open a new tab and set the timeframe to 3s to 5s"),
                                      QStringLiteral("open a new tab and set the target to velocity"),
                                      QStringLiteral("clear the conditions and require speed above 200")}) {
            const auto r = Send(local, reordered);
            Check(Status(r) == "blocked" && untouched() && r.value("message").toString().contains(QLatin1String(" first, then ")),
                  ("a request ran in another order than said: " + r.value("message").toString() + " | " + reordered).toStdString().c_str());
        }
        // The program runner refuses the order itself, whatever a module version sends.
        {
            using forevertas::app::LocalAction;
            using forevertas::app::LocalIntent;
            using forevertas::app::LocalProgramStep;
            const LocalProgramStep nextTab{QStringLiteral("command"), {}, LocalIntent{LocalAction::NextTab, {}}};
            const LocalProgramStep newTab{QStringLiteral("command"), {}, LocalIntent{LocalAction::TabNew, {}}};
            const LocalProgramStep start{QStringLiteral("command"), {}, LocalIntent{LocalAction::Start, {}}};
            const LocalProgramStep seek{QStringLiteral("command"), {}, LocalIntent{LocalAction::Seek, QStringLiteral("5")}};
            const LocalProgramStep place{QStringLiteral("box_place"), {{"ahead_m", 5}}, {}};
            const LocalProgramStep window{QStringLiteral("window"), {{"from_s", 3}, {"to_s", 5}}, {}};
            const auto wrong = [](const QList<LocalProgramStep> &steps) { return !forevertas::app::LocalProgramOrderProblem(steps).isEmpty(); };
            Check(wrong({nextTab, start}) && wrong({nextTab, window}) && wrong({seek, place}), "a program order that means something else passes");
            Check(!wrong({start, nextTab}) && !wrong({window, nextTab}) && !wrong({place, seek}) && !wrong({seek, window}) && !wrong({seek, start}),
                  "a program order that changes nothing is refused");
            forevertas::app::SetVoiceUnderstanding([&](const QJsonObject &request) {
                return QJsonObject{{"interface", 1}, {"id", request.value("id")}, {"context_revision", request.value("context_revision")},
                                   {"module", "old"}, {"kind", "program"},
                                   {"steps", QJsonArray{forevertas::app::EncodeLocalProgramStep(newTab), forevertas::app::EncodeLocalProgramStep(window)}}};
            });
            const auto r = Send(local, QStringLiteral("open a new tab and set the timeframe to 3s to 5s, please"));
            forevertas::app::UseReferenceVoiceUnderstanding();
            Check(Status(r) == "blocked" && untouched() && r.value("message").toString().contains(QLatin1String(" first, then ")),
                  ("the program runner reordered an older module's program: " + r.value("message").toString()).toStdString().c_str());
        }
        search.setConditionScript(QString());
        history.flush();
    }
    // Two listed passes are not a range, an amount of time goes forward, and a checkpoint condition is no search plan.
    {
        using forevertas::app::LocalAction;
        const auto parse = [](const char *text) {
            QString problem;
            return forevertas::app::ParseLocalIntent(QString::fromLatin1(text), problem);
        };
        for (const char *listed : {"disable passes 2 and 5", "turn off passes 1 and 4", "enable passes 1 and 4"})
            Check(!parse(listed), (std::string("two listed passes became a range: ") + listed).c_str());
        for (const char *range : {"disable passes 2 and 3", "disable passes between 2 and 3", "disable passes 2 to 3"}) {
            const auto intent = parse(range);
            Check(intent && intent->action == LocalAction::PassRange && intent->integer == 2 && intent->argument == QLatin1String("off:3"),
                  (std::string("a pass range is not understood: ") + range).c_str());
        }
        for (const char *forward : {"skip 5 seconds", "jump 5 seconds", "skip by 5 seconds", "move the replay by 5 seconds"}) {
            const auto intent = parse(forward);
            Check(intent && intent->action == LocalAction::Seek && intent->argument == QLatin1String("+5"),
                  (std::string("an amount of time does not go forward: ") + forward).c_str());
        }
        for (const char *place : {"skip to 5 seconds", "go to 5 seconds", "jump to 5 seconds"}) {
            const auto intent = parse(place);
            Check(intent && intent->action == LocalAction::Seek && intent->argument == QLatin1String("5"),
                  (std::string("a time to go to is not understood: ") + place).c_str());
        }
        for (const char *back : {"rewind 5 seconds", "rewind by 5 seconds", "go back 5 seconds"}) {
            const auto intent = parse(back);
            Check(intent && intent->action == LocalAction::Rewind && intent->integer == 5000,
                  (std::string("a rewind is not understood: ") + back).c_str());
        }
        Check(forevertas::app::ParseLocalSearchPlan(QStringLiteral("set the input window from 3 to 5 seconds, only when after checkpoint 2")).state ==
                  forevertas::app::PlanParseState::Other, "a setup with a checkpoint condition is taken for a search plan");
        Check(forevertas::app::ParseLocalSearchPlan(QStringLiteral("maximize speed at checkpoint 2 with an input window on optimized cpu")).state !=
                  forevertas::app::PlanParseState::Other, "an incomplete search plan is no longer recognised");
    }
    const auto r = Send(local, QStringLiteral("set a box target 5m in front of the car, 5m by 2m, and set the timeframe to 6.3s to 7s, oh and the car must be travelling upwards"));
    Check(Status(r) == "ok", "the compound request did not apply");
    Check(search.evaluationTargetId() == QLatin1String("volume-entry-time"), "the target is not the box target");
    Check(boxes->count() == boxesBefore + 1, "no new box");
    const auto box = boxes->targets().last().toMap();
    // Ground truth from the run itself, not the app's heading: the direction of travel is the car's displacement
    // around the shown time in the run's own frames (a box "5 m in front" is 5 m along it).
    const auto &runFrames = viewer.selectedRunFrames();
    const auto travelAt = [&](qint64 t) {
        const forevertas::viewer::RaceViewerFrame *before = nullptr, *after = nullptr;
        for (const auto &f : runFrames) {
            if (f.timeMs <= t - 30) before = &f;
            if (!after && f.timeMs >= t + 30) after = &f;
        }
        QVector3D d = (before && after) ? after->position - before->position : QVector3D();
        d.setY(0);
        return d;
    };
    const QVector3D travel = travelAt(viewer.timeMs());
    Check(travel.length() > 0.05f, "the car does not move at the placement time");
    const QVector3D heading = travel.normalized();
    const QVector3D expected = viewer.carPosition() + heading * 5.f;
    // The nose convention against the run's own travel: local +Z points along travel at speed (whole run).
    int along = 0, against = 0;
    for (std::size_t i = 3; i + 3 < runFrames.size(); i += 7) {
        QVector3D d = runFrames[i + 3].position - runFrames[i - 3].position; d.setY(0);
        if (d.length() < 0.5f) continue;  // slow or stopped samples
        QVector3D nose = runFrames[i].rotation.rotatedVector(QVector3D(0.f, 0.f, 1.f)); nose.setY(0);
        if (nose.lengthSquared() < 1e-6f) continue;
        (QVector3D::dotProduct(nose.normalized(), d.normalized()) > 0 ? along : against)++;
    }
    Check(along > 10 && against * 10 < along, ("the car's local +Z is not its nose (along " + std::to_string(along) +
          ", against " + std::to_string(against) + ")").c_str());
    {
        QVector3D nose = viewer.carHeading(); nose.setY(0);
        QVector3D d = travel;
        Check(nose.lengthSquared() > 1e-6f && QVector3D::dotProduct(nose.normalized(), d.normalized()) > 0.5f,
              "carHeading() does not point along the car's travel");
    }
    const QVector3D center(box.value("centerX").toFloat(), box.value("centerY").toFloat(), box.value("centerZ").toFloat());
    Check((center - expected).length() < 0.05f, "the box is not 5 m in front of the car");
    const bool alongX = std::abs(heading.x()) >= std::abs(heading.z());
    Check(std::abs(box.value(alongX ? "sizeX" : "sizeZ").toDouble() - 5) < 1e-6 &&
          std::abs(box.value(alongX ? "sizeZ" : "sizeX").toDouble() - 2) < 1e-6, "the box size is not 5 by 2 along the car");
    const auto settings = search.evaluationTargetSettings();
    // The timeframe is the input modification window of the passes (Mikael's decision).
    const auto passes = search.modifierPasses();
    bool windows = !passes.isEmpty();
    for (const auto &pass : passes) {
        const auto row = pass.toMap();
        if (!row.value("enabled", true).toBool()) continue;
        const auto options = row.value("settings").toMap();
        windows = windows && options.value("minTimeMs").toString() == "6300" && options.value("maxTimeMs").toString() == "7000";
    }
    Check(windows, "the input modification window is not 6.3 s to 7 s");
    Check(search.conditionScript().contains(QStringLiteral("car.velocity.y > 0")), "the upward condition is missing");
    Check(history.undo(), "nothing to undo");
    Check(sameSetup() && search.evaluationTargetId() == QLatin1String("velocity") &&
          search.conditionScript().isEmpty() && search.modifierPasses() == passesBefore,
          "one Undo did not restore the target, conditions and pass windows");
    Check(boxes->count() == boxesBefore, "one Undo did not remove the new box");
    // One edit or the start of a search in the same request.
    auto &prefs = AppPreferences::Instance();
    const bool clear = prefs.voiceRunClearCommands();
    const auto restoreClear = qScopeGuard([&] { prefs.setVoiceRunClearCommands(clear); });
    prefs.setVoiceRunClearCommands(true);
    Check(search.randomizeSeedsOnStart(), "random seeds are not the default");  // (Start draws new ones: no undo step)
    const auto with = Send(local, QStringLiteral("set a box target 5 m in front of the car, 5 by 2, and restart the search every 5 minutes"));
    Check(Status(with) == "ok" && boxes->count() == boxesBefore + 1 && search.autoRestartTimeEnabled(),
          ("a box with one edit did not apply: " + with.value("message").toString()).toStdString().c_str());
    Check(history.undo() && boxes->count() == boxesBefore && !search.autoRestartTimeEnabled() &&
          search.evaluationTargetId() == QLatin1String("velocity"), "one Undo did not take back the box and the edit");
    const auto started = Send(local, QStringLiteral("set a box target 5 m in front of the car, 5 by 2, and start the search"));
    Check(Status(started) == "ok" && boxes->count() == boxesBefore + 1 && search.running(),
          ("a box and start did not start: " + started.value("message").toString()).toStdString().c_str());
    search.stopSearch();
    Check(Until([&] { return !search.running() && !search.stopping(); }), "the search did not stop");
    const auto undone = Send(local, QStringLiteral("undo that"));
    Check(Status(undone) == "ok" && boxes->count() == boxesBefore,
          ("voice undo did not take the box back: " + undone.value("message").toString()).toStdString().c_str());
    // While a search runs no setup step is written, and the reply says so.
    search.setEvaluationTargetId(QStringLiteral("velocity"));
    search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), search.simulationHorizonMs());
    history.reset();
    search.startSearch();
    Check(search.running(), ("the plain search did not start: " + search.validationMessage()).toStdString().c_str());
    const auto script = search.conditionScript();
    for (const auto &text : {QStringLiteral("set a box target 5 m in front of the car, 5 by 2"),
                             QStringLiteral("set a box target 5 m in front of the car, and the car must be travelling upwards")}) {
        const auto busy = Send(local, text);
        Check(Status(busy) == "blocked" && busy.value("message").toString() ==
                      QStringLiteral("This tab is busy. Wait for its current task to finish. Nothing changed.") &&
                      search.evaluationTargetId() == QLatin1String("velocity") && boxes->count() == boxesBefore &&
                      search.conditionScript() == script,
              ("a box was accepted while a search runs: " + busy.value("message").toString()).toStdString().c_str());
    }
    search.stopSearch();
    Check(Until([&] { return !search.running() && !search.stopping(); }), "the plain search did not stop");
    std::cout << "Voice program: box 5 m ahead, 5 by 2, inputs change 6.3-7 s, upwards; one Undo; 3 refusals changed nothing\n";
}

// Typed commands follow the saved execution choice (Preferences > Voice), and a change applied through its card is a
// voice edit that "undo" takes back.
void CheckTypedClearCommands(const QString &packs, const QString &replay) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    search.setReplayPath(replay);
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    Check(Until([&] { return viewer.loaded() && !viewer.loading() && !search.tas()->mapKey().isEmpty(); }),
          "map did not load");
    fixture.tabs().library().adopt(search.tas());
    QTest::qWait(200);
    history.reset();
    auto &prefs = AppPreferences::Instance();
    const auto say = [&](const QString &text) {
        const auto r = Send(local, text);
        std::cout << "  " << text.toStdString() << " -> " << Status(r).toStdString() << ": "
                  << r.value(QStringLiteral("message")).toString().section(u'\n', 0, 0).toStdString() << '\n';
        return r;
    };
    const QString restart = QStringLiteral("restart the search every 5 minutes");

    // a fresh profile saves "cpu,remote", but only the CPU is there: it already searches on the CPU only
    search.setSearchDeviceIds(QStringLiteral("cpu,remote"));
    if (search.resolvedSearchDevices() == QStringList{QStringLiteral("cpu")}) {
        const auto cpu = say(QStringLiteral("use the cpu only"));
        Check(Status(cpu) == "ok" && cpu.value(QStringLiteral("message")).toString().contains(QStringLiteral("already")),
              "use the CPU asked again although the CPU is the only device in use");
    }
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    prefs.setVoiceRunClearCommands(false);
    const auto card = say(restart);
    Check(Status(card) == "review" && !search.autoRestartTimeEnabled(),
          "with Review every transcript a typed change did not stop at its card");
    const auto applied = local.confirm(Ticket(card));
    Check(Status(applied) == "ok" && search.autoRestartTimeEnabled(), "the card did not apply the change");
    Check(Status(say(QStringLiteral("undo that"))) == "ok" && !search.autoRestartTimeEnabled(),
          "typed undo did not take back a change applied through its card");

    prefs.setVoiceRunClearCommands(true);
    Check(Status(say(restart)) == "ok" && search.autoRestartTimeEnabled(),
          "with Run clear commands a typed clear command did not run at once");
    Check(Status(say(QStringLiteral("undo that"))) == "ok" && !search.autoRestartTimeEnabled(),
          "typed undo did not take back a typed clear command");
    const auto backend = search.simulationBackendId();
    Check(Status(say(QStringLiteral("use the reference simulation"))) == "ok" && search.simulationBackendId() != backend,
          "with Run clear commands a typed simulation change did not run at once");
    Check(Status(say(QStringLiteral("undo that"))) == "ok" && search.simulationBackendId() == backend,
          "typed undo did not take back the simulation change");
    Check(!prefs.voiceConfirmConsequences(), "extra confirmations should be off on a fresh profile");
    prefs.setVoiceConfirmConsequences(true);
    const auto guarded = say(QStringLiteral("start the search"));
    Check(Status(guarded) == "review" && !search.running(), "opt-in search confirmation missing");
    local.cancel();
    prefs.setVoiceConfirmConsequences(false);
    const auto start = say(QStringLiteral("start the search"));
    Check((Status(start) == "ok" || Status(start) == "accepted") && search.running(),"clear typed start did not run");
    const auto stop = say(QStringLiteral("stop the search"));
    Check((Status(stop) == "ok" || Status(stop) == "accepted") && Until([&]{return !search.running();}),"clear typed stop did not run");
    prefs.setVoiceRunClearCommands(false);
    std::cout << "PASS: typed commands follow the execution choice; card-applied changes undo" << std::endl;
}

void CheckRegistryCommands(const QString &packs, const QString &replay) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    search.setReplayPath(replay);
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    search.setRandomizeSeedsOnStart(false);
    search.setSimulationHorizonMs(QStringLiteral("1000"));
    search.setPreviewExtentMs(QStringLiteral("1000"));
    search.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("990"));
    search.setEvaluationTargetId(QStringLiteral("velocity"));
    search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() > 60 &&
                             !search.tas()->mapKey().isEmpty() && viewer.selectedRunFrames().size() > 60; }),
          "map did not load");
    {
        const auto setupBefore = search.setup()->values();
        const auto script = search.baseInputScript();
        const auto layout = Send(local, QStringLiteral("show the map layout"));
        Check(Status(layout) == "ok" && layout.value("data").toMap().contains("travelled_m"),
              "sampled route and map markers");
        Check(Status(Send(local, QStringLiteral("compare all splits with the comparison car"))) == "blocked",
              "missing comparator must not silently use the base");
        Check(setupBefore == search.setup()->values() && script == search.baseInputScript(), "route reads must be inert");
    }
    // As the app does once a tab's map is known (TabManager::adoptIfMapped),
    // so History follows this map.
    fixture.tabs().library().adopt(search.tas());
    QTest::qWait(200);
    history.reset();
    const auto data = [](const QVariantMap &r) { return r.value(QStringLiteral("data")).toMap(); };
    const auto review = [&](const QString &text) {
        const auto setup = search.setup()->values();
        const auto base = search.baseInputScript();
        const auto r = Send(local, text);
        if (Status(r) != QLatin1String("review"))
            std::cerr << text.toStdString() << " -> " << Status(r).toStdString() << ": "
                      << r.value(QStringLiteral("message")).toString().toStdString() << '\n';
        Check(Status(r) == "review" && !Ticket(r).isEmpty() && search.setup()->values() == setup &&
              search.baseInputScript() == base, "an edit did not stop at review, or changed state early");
        return r;
    };
    const auto confirm = [&](const QVariantMap &r) {
        const auto done = local.confirm(Ticket(r));
        if (Status(done) != QLatin1String("ok") && Status(done) != QLatin1String("accepted"))
            std::cerr << "confirm -> " << Status(done).toStdString() << ": "
                      << done.value(QStringLiteral("message")).toString().toStdString() << '\n';
        return done;
    };

    // viewer.telemetry: the exact frame at the shown tick.
    Check(Status(Send(local, QStringLiteral("go to 0.50"))) == "ok" && viewer.timeMs() == 500, "seek for telemetry");
    const auto car = Send(local, QStringLiteral("show car state"));
    const auto &frames = viewer.selectedRunFrames();
    const auto frame = std::find_if(frames.begin(), frames.end(), [](const auto &f) { return f.timeMs == 500; });
    Check(Status(car) == "ok" && frame != frames.end() && data(car).value("time_ms").toLongLong() == 500 &&
          std::abs(data(car).value("speed_kmh").toDouble() - frame->linearSpeed.length() * 3.6) < 1e-6 &&
          data(car).value("gas").toDouble() == frame->accelerate && data(car).value("gear").toInt() == frame->gear,
          "car state differs from the viewer's own frame");
    std::cout << "telemetry: " << car.value("message").toString().toStdString() << '\n';

    // map.checkpoints: count and pickups from the run's frames.
    const auto cps = Send(local, QStringLiteral("list checkpoints"));
    int pickups = 0;
    for (std::size_t i = 1; i < frames.size(); ++i)
        pickups += static_cast<int>(frames[i].checkpointsCollected - frames[i - 1].checkpointsCollected);
    Check(Status(cps) == "ok" && data(cps).value("total").toUInt() == frames.back().checkpointsTotal &&
          data(cps).value("pickup_ms").toList().size() == pickups, "checkpoint list differs from the run");
    std::cout << "checkpoints: " << cps.value("message").toString().toStdString() << '\n';

    // search.set_strategy / search.set_target: live option lists only.
    for (const bool strategy : {true, false}) {
        const auto options = strategy ? search.searchAlgorithmOptions() : search.evaluationTargetOptions();
        const auto now = strategy ? search.searchAlgorithmId() : search.evaluationTargetId();
        QVariantMap other;
        for (const auto &o : options)
            if (o.toMap().value("id").toString() != now) { other = o.toMap(); break; }
        Check(!other.isEmpty(), "fixture has a single option");
        const auto verb = strategy ? QStringLiteral("set strategy to ") : QStringLiteral("set target to ");
        const auto setup = search.setup()->values();
        const auto r = review(verb + other.value("label").toString().toLower());
        Check(data(r).value("id") == other.value("id"), "review named another option");
        Check(Status(confirm(r)) == "ok" &&
              (strategy ? search.searchAlgorithmId() : search.evaluationTargetId()) == other.value("id").toString(),
              "confirmed option not applied");
        Check(history.undo(), "no undo step for the option");
        Check((strategy ? search.searchAlgorithmId() : search.evaluationTargetId()) == now, "undo did not restore the option id");
        // EditHistory restores a factory-default selection as an explicit
        // stored value (as Ctrl+Z after a manual change does); nothing else.
        auto restored = search.setup()->values();
        for (const auto &key : restored.keys())
            if (key.startsWith(QStringLiteral("selection/")) && !setup.contains(key) && restored.value(key).toString() == now)
                restored.remove(key);
        Check(restored == setup, "undo left other setup values changed");
        const auto settled = search.setup()->values();
        QString why;
        Check(!ParseLocalIntent(verb + other.value("label").toString().toLower() + QStringLiteral(" no wait"), why),
              "a retracted option name parsed");
        if (strategy) {
            const auto spoken = Send(local, QStringLiteral("set strategy to basic brute force"));
            Check(Status(spoken) == "review" || Status(spoken) == "ok", "a split compound name did not resolve");
            local.cancel();
        }
        // The parser refuses a name the search registry does not have (invalid);
        // the controller blocks one it cannot resolve. Either way nothing runs.
        const auto unknownName = Status(Send(local, verb + QStringLiteral("no such thing")));
        Check((unknownName == "blocked" || unknownName == "invalid") &&
              QStringList{QStringLiteral("blocked"), QStringLiteral("invalid")}.contains(
                  Status(Send(local, verb + other.value("label").toString() + QStringLiteral(" and start the search")))) &&
              search.setup()->values() == settled, "unknown or extended option name was applied");
        const auto same = Send(local, verb + OptionLabelForTest(options, now));
        Check(Status(same) == "ok" && search.setup()->values() == settled && !history.canUndo(),
              "re-selecting the current option wrote something");
    }
    history.reset();

    // "Run clear commands on release" (speakFinal, the guided cursor on): a clear spoken command applies at once,
    // Review-class edits included, as one undo step; a seek never waits for the cursor; a deletion and a search start
    // keep their card; the review-every-transcript path (submitSpeech) keeps the card for every edit.
    {
        const auto baseAtStart = search.baseInputScript();
        const auto spoken = [&](const QString &t) {
            return local.speakFinal(local.begin(), t, QVariantList{QVariantMap{{"text", t}, {"score", -1.}}}, -1, true, true, true);
        };
        const auto seek = spoken(QStringLiteral("go to 0.6 seconds"));
        Check(Status(seek) == "ok" && viewer.timeMs() == 600, "a clear spoken seek waited for the guided cursor (prepared)");
        const auto options = search.evaluationTargetOptions();
        const auto now = search.evaluationTargetId();
        QVariantMap other;
        for (const auto &o : options)
            if (o.toMap().value("id").toString() != now) { other = o.toMap(); break; }
        const auto target = spoken(QStringLiteral("set target to ") + other.value("label").toString().toLower());
        Check(Status(target) == "ok" && search.evaluationTargetId() == other.value("id").toString(),
              "a clear spoken target change showed a card instead of applying");
        Check(history.undo() && search.evaluationTargetId() == now, "the applied target change is not one undo step");
        history.reset();
        const auto strategies = search.searchAlgorithmOptions();
        const auto nowStrategy = search.searchAlgorithmId();
        QVariantMap otherStrategy;
        for (const auto &o : strategies)
            if (o.toMap().value("id").toString() != nowStrategy) { otherStrategy = o.toMap(); break; }
        const auto strategy = spoken(QStringLiteral("set strategy to ") + otherStrategy.value("label").toString().toLower());
        Check(Status(strategy) == "ok" && search.searchAlgorithmId() == otherStrategy.value("id").toString(),
              "a clear spoken strategy change showed a card");
        Check(history.undo() && search.searchAlgorithmId() == nowStrategy, "the applied strategy change is not one undo step");
        history.reset();
        // an input to delete: added through the ordinary reviewed path
        Check(Status(confirm(review(QStringLiteral("press left at 0.30 seconds")))) == "ok", "could not add an input to delete");
        history.reset();
        const auto scriptBefore = search.baseInputScript();
        // a time just before the base's first input, so that the deletion would remove something
        double firstInput = -1;
        for (const auto &line : scriptBefore.split(u'\n')) {
            bool ok = false;
            const double t = line.section(u' ', 0, 0).toDouble(&ok);
            if (ok && t > 0.02) { firstInput = t; break; }
        }
        Check(firstInput > 0, "the base has no input to delete in this fixture");
        auto &execPrefs=AppPreferences::Instance();
        execPrefs.setVoiceConfirmConsequences(false);
        const auto deletePhrase=QStringLiteral("delete inputs after %1 seconds").arg(QString::number(firstInput - 0.01, 'f', 2));
        const auto unguarded=spoken(deletePhrase);
        Check(Status(unguarded)=="ok" && search.baseInputScript()!=scriptBefore,
              "unambiguous input deletion did not run in clear-command mode");
        Check(Status(spoken(QStringLiteral("undo that")))=="ok" && search.baseInputScript()==scriptBefore,
              "undo did not restore the actual input bytes");
        execPrefs.setVoiceConfirmConsequences(true);
        const auto removal = spoken(QStringLiteral("delete inputs after %1 seconds").arg(QString::number(firstInput - 0.01, 'f', 2)));
        if (Status(removal) == "ok" || search.baseInputScript() != scriptBefore)
            std::cerr << "deletion -> " << Status(removal).toStdString() << " " << removal.value("command").toString().toStdString() << ": "
                      << removal.value("message").toString().toStdString() << (search.baseInputScript() != scriptBefore ? " (script changed)" : "") << std::endl;
        Check(Status(removal) != "ok" && search.baseInputScript() == scriptBefore, "a spoken deletion ran without its card");
        local.cancel();
        const auto start = spoken(QStringLiteral("start the search"));
        Check(Status(start) != "ok" && Status(start) != "accepted" && !search.running(), "a spoken search start ran without its card");
        local.cancel();
        const auto setupBefore = search.setup()->values();
        const auto staged = local.submitSpeech(local.begin(), QStringLiteral("set target to ") + other.value("label").toString().toLower(), 1.);
        Check(Status(staged) == "review" && search.setup()->values() == setupBefore,
              "the review-every-transcript path applied a target change without its card");
        local.cancel();
        history.reset();
        execPrefs.setVoiceConfirmConsequences(false);
        // Every class that applies at once: exactly one undo step, taken back by Edit > Undo and by "undo that".
        const auto state = [&] {
            QVariantMap m = search.setup()->values();
            // the restart switches are compared through their properties below: an undo may store a default "off"
            // explicitly where nothing was stored (as Ctrl+Z after a manual change does)
            for (const auto &k : m.keys())
                if (k.startsWith(QStringLiteral("search/autoRestart")) ||
                    (m.value(k).typeId() == QMetaType::QString && m.value(k).toString().isEmpty()))
                    m.remove(k);  // an empty stored value is the default, as nothing stored is
            for (const char *name : {"baseInputScript", "simulationHorizonMs", "searchDeviceIds",
                                     "randomizeSeedsOnStart", "autoRestartDuration", "autoRestartAttempts", "autoRestartStall",
                                     "autoRestartTimeEnabled", "autoRestartAttemptsEnabled", "autoRestartStallEnabled",
                                     "searchAlgorithmId", "evaluationTargetId"})
                m.insert(QString::fromLatin1(name), search.property(name));
            m.insert(QStringLiteral("passes"), search.modifierPasses());
            m.insert(QStringLiteral("workers"), AppPreferences::Instance().cpuWorkerCount());
            return m;
        };
        QStringList applied, skipped;
        const auto classCheck = [&](const QString &said) {
            history.reset();
            const auto before = state();
            const auto steps = history.recordedSteps();
            const auto r = spoken(said);
            if ((Status(r) != "ok" && Status(r) != "accepted") || state() == before) {
                skipped << said + QStringLiteral(" -> ") + Status(r);
                local.cancel();
                return;
            }
            applied << said;
            Check(history.recordedSteps() == steps + 1, ("not exactly one undo step: " + said).toStdString().c_str());
            // spoken undo right after the change (it takes back only the last voice edit, while nothing else changed)
            const auto differs = [&](const char *when) {
                const auto now = state();
                for (const auto &k : before.keys())
                    if (before.value(k) != now.value(k))
                        std::cerr << "  " << when << " differs: " << k.toStdString() << " before=" << before.value(k).toString().toStdString()
                                  << " now=" << now.value(k).toString().toStdString() << std::endl;
                for (const auto &k : now.keys())
                    if (!before.contains(k)) std::cerr << "  " << when << " new key: " << k.toStdString() << "=" << now.value(k).toString().toStdString() << std::endl;
            };
            const auto undone = spoken(QStringLiteral("undo that"));
            if (state() != before) differs("after spoken undo");
            static const QRegularExpression capabilityId(QStringLiteral(
                    R"(\b(?:tas|search|passes|tabs|setups|results|viewer|app|history|settings|notifications|guide|voice)\.[a-z_]+\b)"));
            for (const auto &shown : {r.value("message").toString(), undone.value("message").toString()})
                Check(!capabilityId.match(shown).hasMatch(), ("a capability id shown to the person: " + shown).toStdString().c_str());
            Check(undone.value("message").toString().contains(QString(said).remove(QRegularExpression(QStringLiteral("[.,]$"))).left(12),
                                                               Qt::CaseInsensitive) ||
                  !undone.value("message").toString().contains(QStringLiteral("Undone: ")) ||
                  undone.value("message").toString().size() > 20,
                  ("spoken undo names no change: " + undone.value("message").toString()).toStdString().c_str());
            std::cout << "  undo says: " << undone.value("message").toString().toStdString() << std::endl;
            Check(Status(undone) == "ok" && state() == before,
                  ("spoken undo did not take it back: " + said + " -> " + undone.value("message").toString()).toStdString().c_str());
            const auto redone = spoken(QStringLiteral("redo that"));
            Check(Status(redone) == "ok" && state() != before, ("spoken redo did not put it back: " + said).toStdString().c_str());
            // and Edit > Undo takes the same step back
            const bool undoOk = history.undo();
            if (state() != before) {
                const auto now = state();
                for (const auto &k : before.keys())
                    if (before.value(k) != now.value(k))
                        std::cerr << "  after undo differs: " << k.toStdString() << " before=" << before.value(k).toString().toStdString()
                                  << " now=" << now.value(k).toString().toStdString() << std::endl;
            }
            Check(undoOk && state() == before, ("Edit > Undo did not take it back: " + said).toStdString().c_str());
        };
        for (const QString &said : {QStringLiteral("restart the search every 5 minutes"),
                                    QStringLiteral("restart the search after 500 attempts"),
                                    QStringLiteral("restart the search after 2 minutes without improvement"),
                                    QStringLiteral("set search end to 12.5 seconds"),
                                    QStringLiteral("press left at 0.40 seconds"),
                                    QStringLiteral("use 3 cpu workers"),
                                    QStringLiteral("add a random steering pass"),
                                    QStringLiteral("randomize seeds on start"),
                                    QStringLiteral("use the optimized cpu simulation"),
                                    QStringLiteral("use the reference simulation"),
                                    QStringLiteral("set a box target 5 m in front of the car, 4 by 2")})
            classCheck(said);
        // turning restarts off needs one on first
        spoken(QStringLiteral("restart the search every 5 minutes"));
        classCheck(QStringLiteral("turn off automatic restarts"));
        classCheck(QStringLiteral("disable pass 1"));
        classCheck(QStringLiteral("duplicate pass 1"));
        Check(applied.size() >= 8, ("too few classes applied in this fixture: " + applied.join(", ")).toStdString().c_str());
        std::cout << "APPLY CLEAR UNDO: one undo step each, Edit > Undo and spoken undo: " << applied.join(" | ").toStdString()
                  << " ; not applicable here: " << skipped.join(" | ").toStdString() << std::endl;
        execPrefs.setVoiceConfirmConsequences(true);
        for (const QString &said : {QStringLiteral("rename this tab to speed test"), QStringLiteral("rename the tas to speed test")}) {
            const auto r = spoken(said);
            Check(Status(r) == "review", ("a change the edit history cannot take back applied without its card: " + said).toStdString().c_str());
            local.cancel();
        }
        // card texts and answers name things in words, never by internal id
        {
            static const QRegularExpression ids(QStringLiteral(
                    R"(\b(?:basic-brute-force|tree-search|optimized-cpu|multi-threaded-cpu|precise-finish-time|volume-entry-time|manualDrive|tases)\b|\bon cpu\b|\(now: (?:first|every|off|reference)\))"));
            for (const QString &said : {QStringLiteral("start the search"), QStringLiteral("use the reference simulation"),
                                        QStringLiteral("use the optimized cpu simulation"), QStringLiteral("show the tas list panel"),
                                        QStringLiteral("show the manual drive panel")}) {
                const auto r = spoken(said);
                const auto shown = r.value("message").toString();
                Check(!ids.match(shown).hasMatch(), ("an internal id in what the person reads: " + shown).toStdString().c_str());
                std::cout << "  says: " << said.toStdString() << " -> " << shown.toStdString() << std::endl;
                if (Status(r) == "review") local.cancel();
                else if (history.canUndo()) history.undo();
            }
        }
        // leave the fixture as found: the base inputs, and no restart rule (an attempt alert needs none)
        search.setBaseInputScript(baseAtStart);
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        history.reset();
        execPrefs.setVoiceConfirmConsequences(false);
        std::cout << "APPLY CLEAR: seek applies (no guided wait), target and strategy apply as one undo step, deletion and "
                     "search start keep their card, review-every-transcript keeps every card PASS\n";
    }

    // search.use_cpu
    search.setSearchDeviceIds(QString());
    if (search.searchDeviceIds() != QLatin1String("cpu")) {
        const auto before = search.searchDeviceIds();
        history.reset();
        const auto r = review(QStringLiteral("use the cpu only"));
        Check(Status(confirm(r)) == "ok" && search.searchDeviceIds() == "cpu", "cpu choice not applied");
        Check(history.undo() && search.searchDeviceIds() == before, "undo did not restore the devices");
        search.setSearchDeviceIds(QStringLiteral("cpu"));
    }
    Check(Status(Send(local, QStringLiteral("use the cpu only"))) == "ok", "already-cpu was not a no-op answer");
    history.reset();

    // tas.delete_inputs_after (+ the app's Undo, + tas.undo_base)
    const auto script = QStringLiteral("0.00 press up\n0.50 press left\n0.80 rel left\n");
    search.setBaseInputScript(script);
    history.reset();
    QString reason;
    const auto spoken = ParseLocalIntent(QStringLiteral("delete all inputs after five seconds"), reason);
    Check(spoken && spoken->action == LocalAction::DeleteInputsAfter && spoken->integer == 5000 &&
          NeedsIndependentShortVoice(*spoken) &&
          ConfirmShortVoiceIntent(*spoken, QStringLiteral("delete all inputs after 5 seconds")) &&
          !ConfirmShortVoiceIntent(*spoken, QStringLiteral("delete all inputs after nine seconds")), "spoken cut time");
    Check(!ParseLocalIntent(QStringLiteral("delete all inputs after 0.005 seconds"), reason) &&
          !ParseLocalIntent(QStringLiteral("delete all inputs after five seconds and start the search"), reason),
          "unaligned or extended cut accepted");
    auto cut = review(QStringLiteral("delete all inputs after 0.6 seconds"));
    Check(Status(confirm(cut)) == "ok" && search.baseInputScript() == QStringLiteral("0.00 press up\n0.50 press left\n"),
          "only the later line should be gone");
    Check(history.undo() && search.baseInputScript() == script, "app undo did not restore the cut");
    cut = review(QStringLiteral("delete all inputs after 0.4 seconds"));
    Check(Status(confirm(cut)) == "ok" && search.baseInputScript() == QStringLiteral("0.00 press up\n"), "cut of two lines");
    const auto back = review(QStringLiteral("undo the last base change"));
    Check(Status(confirm(back)) == "ok" && search.baseInputScript() == script, "base undo did not restore the cut");
    Check(Status(Send(local, QStringLiteral("delete all inputs after 2 seconds"))) == "ok" &&
          search.baseInputScript() == script, "nothing-to-delete wrote");
    search.setBaseInputScript(QStringLiteral("0.00 press up\n0.20-0.90 press left\n"));
    Check(Status(Send(local, QStringLiteral("delete all inputs after 0.5 seconds"))) == "blocked", "split a held range");
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    history.reset();

    // search.evaluate_base + search.base_score
    Check(Status(Send(local, QStringLiteral("show base score"))) == "blocked" || !search.baseEvaluationText().isEmpty(),
          "a missing evaluation was reported as a score");
    const auto eval = review(QStringLiteral("evaluate the base"));
    Check(Status(confirm(eval)) == "accepted", "evaluation not started");
    Check(Until([&] { return !search.evaluatingBase(); }, 20000) && !search.baseEvaluationText().isEmpty(), "evaluation did not finish");
    const auto score = Send(local, QStringLiteral("show base score"));
    Check(Status(score) == "ok" && score.value("message").toString().contains(search.baseEvaluationText().simplified().left(40)),
          "base score is not the app's evaluation text");
    std::cout << "base score: " << score.value("message").toString().toStdString() << '\n';

    // tas.keep_best after a short real search, then tas.undo_base
    Check(Status(Send(local, QStringLiteral("keep the current best"))) == "blocked" || !search.bestInputsText().isEmpty(),
          "kept a missing best");
    Check(Status(Send(local, QStringLiteral("ping me at 5000 attempts"))) == "blocked",
          "bound an attempt alert with no job");
    search.startLocalSearch(search.resolvedSearchDevices());
    Check(Until([&] { return search.running(); }, 5000), "search did not start");
    {
        QSignalSpy pings(&search, &SearchController::localSearchPing);
        const auto serial = search.searchSerial();
        const auto setup = search.setup()->values();
        const auto far = review(QStringLiteral("ping me at 900000000 attempts"));
        Check(!search.localAttemptAlert() && Status(confirm(far)) == "ok" && search.localAttemptAlert() == 900000000,
              "attempt alert did not stay inert until review");
        Check(Status(Send(local, QStringLiteral("ping me at 5000 attempts"))) == "blocked",
              "an existing alert was silently replaced");
        const auto remove = review(QStringLiteral("remove my attempt alert"));
        Check(Status(confirm(remove)) == "ok" && !search.localAttemptAlert() && search.running(),
              "removing an alert stopped the search");
        const auto threshold = quint64(search.attemptCount()) + 2;
        const auto near = review(QStringLiteral("ping me at %1 attempts").arg(threshold));
        Check(Status(confirm(near)) == "ok" &&
              Until([&] { return !pings.isEmpty(); }, 10000), "no threshold crossing from the running worker");
        const auto event = pings.first().at(0).toMap();
        const auto at = event.value("attempts").toULongLong();
        Check(event.value("threshold").toULongLong() == threshold && at >= threshold &&
              event.value("search_id").toULongLong() == serial && !search.localAttemptAlert() &&
              Until([&] { return search.attemptCount() > double(at); }, 10000) &&
              pings.size() == 1 && search.running() && search.setup()->values() == setup,
              "one-shot observed the wrong job, retriggered or changed the search");
        Check(Status(Send(local, QStringLiteral("ping me at 1 attempts"))) == "blocked" &&
              !search.changeLocalAttemptAlert(serial + 1, search.localAttemptAlertRevision(), 900000000),
              "past target or mismatched job accepted");
        Check(Status(confirm(review(QStringLiteral("ping me at 900000000 attempts")))) == "ok",
              "re-arm after firing");
    }
    Check(Until([&] { return !search.bestInputsText().trimmed().isEmpty() &&
                             search.bestInputsText() != search.baseInputScript(); }, 15000), "no distinct best");
    search.stopSearch();
    Check(Until([&] { return !search.running() && !search.stopping(); }, 10000), "search did not stop");
    const auto base = search.baseInputScript();
    const auto best = search.bestInputsText();
    Check(!search.localAttemptAlert(), "an attempt alert escaped the stopped search");
    {
        const auto phrase = QStringLiteral("export the best inputs as finish run");
        auto &prefs = AppPreferences::Instance();
        // TestTabs isolates real searches through an environment override.
        // Explicit exports deliberately refuse an override, even if a folder
        // is chosen. Exercise both cases, restoring the fixture before reads.
        const auto root = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
        QTemporaryDir chosen, other;
        prefs.setResultsFolder(chosen.path());
        Check(!root.isEmpty() && Status(Send(local, phrase)) == "blocked",
              "an environment override redirected a voice export");
        qunsetenv("FOREVERTAS_AUTORESTARTS_ROOT");
        const auto restore = qScopeGuard([&] {
            prefs.setResultsFolder({});
            qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root);
        });
        Check(chosen.isValid() && other.isValid(), "cannot create isolated results roots");
        prefs.setResultsFolder({});
        Check(Status(Send(local, phrase)) == "blocked", "exported without a user-selected folder");
        prefs.setResultsFolder(chosen.path());
        const auto expected = chosen.filePath(QStringLiteral("forevertas-best-finish-run.txt"));
        const auto pending = review(phrase);
        Check(!QFileInfo::exists(expected), "export wrote before manual review");
        prefs.setResultsFolder(other.path());
        // The native library saves its ordinary TAS metadata as the
        // folder changes. Neither location may receive the reviewed file.
        const auto redirected = local.confirm(Ticket(pending));
        Check(Status(redirected) == "stale", "a changed export destination was not stale");
        Check(!QFileInfo::exists(expected) &&
              !QFileInfo::exists(other.filePath(QFileInfo(expected).fileName())),
              "export changed destination after review");
        prefs.setResultsFolder(chosen.path());
        auto racePlan = PrepareLocalResultExport(chosen.path(), QStringLiteral("finish run"), best.toUtf8());
        Check(racePlan && !racePlan->publish("other bytes") && !QFileInfo::exists(expected),
              "export replaced the reviewed contents");
        const auto exported = confirm(review(phrase));
        QFile saved(expected);
        Check(Status(exported) == "ok" && data(exported).value("path").toString() == expected &&
              saved.open(QIODevice::ReadOnly) && saved.readAll() == best.toUtf8(),
              "named export did not match the reviewed best");
        saved.close();
        Check(!racePlan->publish(best.toUtf8()) && Status(Send(local, phrase)) == "blocked",
              "an existing file could have been replaced");
        const auto undo = review(QStringLiteral("undo the last export"));
        Check(saved.open(QIODevice::WriteOnly | QIODevice::Truncate) && saved.write("edited") == 6,
              "cannot exercise a post-review user edit");
        saved.close();
        Check(Status(local.confirm(Ticket(undo))) == "blocked" && saved.open(QIODevice::ReadOnly) &&
              saved.readAll() == "edited", "Undo could discard a modified export");
        saved.close();
    }
    history.reset();
    const auto keep = review(QStringLiteral("keep the current best"));
    Check(Status(confirm(keep)) == "ok" && search.baseInputScript() == best, "best was not kept as base");
    const auto undoKeep = review(QStringLiteral("undo the last base change"));
    Check(Status(confirm(undoKeep)) == "ok" && search.baseInputScript() == base, "undo base did not restore");

    // passes.add / set_one / move / remove: by number in the live list, one Undo each.
    history.reset();
    const auto passes0 = search.modifierPasses();
    QString addName;
    for (const auto &o : search.modifierOptions()) { addName = o.toMap().value("label").toString(); break; }
    Check(!addName.isEmpty(), "no pass types");
    auto pr = review(QStringLiteral("add a ") + addName.toLower() + QStringLiteral(" pass"));
    Check(Status(confirm(pr)) == "ok" && search.modifierPasses().size() == passes0.size() + 1, "pass not added");
    const int added = static_cast<int>(search.modifierPasses().size());
    pr = review(QStringLiteral("disable pass %1").arg(added));
    Check(Status(confirm(pr)) == "ok" && !search.modifierPasses().last().toMap().value("enabled", true).toBool(),
          "pass not disabled");
    Check(Status(Send(local, QStringLiteral("disable pass %1").arg(added))) == "ok", "repeat disable was not a no-op");
    pr = review(QStringLiteral("move pass %1 to position 1").arg(added));
    Check(Status(confirm(pr)) == "ok" && !search.modifierPasses().first().toMap().value("enabled", true).toBool(),
          "pass not moved");
    pr = review(QStringLiteral("remove pass 1"));
    Check(Status(confirm(pr)) == "ok" && search.modifierPasses() == passes0, "remove did not restore the list");
    for (int i = 0; i < 4; ++i) Check(history.undo(), "each pass edit is one undo step");
    Check(search.modifierPasses() == passes0 && !history.canUndo(), "undo chain did not end at the original passes");
    Check(Status(Send(local, QStringLiteral("remove pass 99"))) == "blocked" &&
          Status(Send(local, QStringLiteral("move pass 1 to position 99"))) == "blocked" &&
          QStringList{QStringLiteral("blocked"), QStringLiteral("invalid")}.contains(
                  Status(Send(local, QStringLiteral("add a frobnicate pass")))) &&
          !ParseLocalIntent(QStringLiteral("remove pass 2 and start the search"), reason) &&
          search.modifierPasses() == passes0, "out-of-range or unknown pass edit accepted");
    const auto two = ParseLocalIntent(QStringLiteral("disable pass two"), reason);
    Check(two && two->action == LocalAction::PassSetOne && two->integer == 2 && two->argument == "off" &&
          NeedsIndependentShortVoice(*two) && !ConfirmShortVoiceIntent(*two, QStringLiteral("enable pass two")) &&
          !ConfirmShortVoiceIntent(*two, QStringLiteral("disable pass three")), "spoken pass number or direction drift");
    // Observed free-decoder spellings of generated speech agree only on the same number.
    Check(ConfirmShortVoiceIntent(*two, QStringLiteral("disabled past to")) &&
          !ConfirmShortVoiceIntent(*two, QStringLiteral("disabled past three")) &&
          !ConfirmShortVoiceIntent(*two, QStringLiteral("enabled past to")), "pass witness repair");
    const auto moveIt = ParseLocalIntent(QStringLiteral("move pass three to position one"), reason);
    Check(moveIt && ConfirmShortVoiceIntent(*moveIt, QStringLiteral("move cast free to position one")) &&
          !ConfirmShortVoiceIntent(*moveIt, QStringLiteral("move cast free to position two")), "move witness repair");
    const auto fourWorkers = ParseLocalIntent(QStringLiteral("use four cpu workers"), reason);
    const auto twoWorkers = ParseLocalIntent(QStringLiteral("use two cpu workers"), reason);
    Check(fourWorkers && twoWorkers && ConfirmShortVoiceIntent(*fourWorkers, QStringLiteral("use far superior workers")) &&
          ConfirmShortVoiceIntent(*twoWorkers, QStringLiteral("used to workers")) &&
          ConfirmShortVoiceIntent(*twoWorkers, QStringLiteral("use to cp you workers")) &&
          !ConfirmShortVoiceIntent(*twoWorkers, QStringLiteral("use far superior workers")), "worker witness repair");

    // Spoken letters of "CPU" are the same word.
    const auto letters = ParseLocalIntent(QStringLiteral("use two c p u workers"), reason);
    const auto spokenCpu = ParseLocalIntent(QStringLiteral("search on the c p u only"), reason);
    Check(letters && letters->action == LocalAction::CpuWorkers && letters->integer == 2 &&
          spokenCpu && spokenCpu->action == LocalAction::UseCpu, "CPU letters not read as cpu");
    // settings.cpu_workers: an app preference, one Undo step.
    history.reset();
    const auto workers0 = AppPreferences::Instance().cpuWorkerCount();
    const int cores = std::max(1, QThread::idealThreadCount());
    const int wanted = workers0 == QLatin1String("1") ? std::min(2, cores) : 1;
    if (wanted != workers0.toInt()) {
        const auto wr = review(QStringLiteral("use %1 cpu workers").arg(wanted));
        Check(Status(confirm(wr)) == "ok" && AppPreferences::Instance().cpuWorkerCount() == QString::number(wanted),
              "worker count not applied");
        Check(history.undo() && AppPreferences::Instance().cpuWorkerCount() == workers0, "undo did not restore workers");
    }
    Check(Status(Send(local, QStringLiteral("use %1 cpu workers").arg(cores + 1))) == "blocked" &&
          AppPreferences::Instance().cpuWorkerCount() == workers0, "more workers than cores accepted");

    // The model is lazy: an explicit command may request a listing, but
    // must not masquerade as an open panel or turn an unread list into zero.
    auto *const model = fixture.tabs().history();
    Check(model && !model->historyShown() && model->search().isEmpty(), "unexpected open History before listing");
    QSignalSpy listings(&local, &LocalControl::historyListingFinished);
    const auto firstListing = Send(local, QStringLiteral("list saved results"));
    Check((Status(firstListing) == "accepted" || Status(firstListing) == "ok") &&
          Until([&] { return !model->loading() && model->searches()->count() > 0; }),
          "explicit History query failed to request a grouped listing");
    if (Status(firstListing) == "accepted") {
        Check(Until([&] { return listings.size() == 1; }) &&
              Status(listings.first().at(0).toMap()) == "ok" &&
              listings.first().at(0).toMap().value("request") == firstListing.value("request"),
              "lazy History did not answer the original ticket");
    }
    const auto groups = Send(local, QStringLiteral("list saved results"));
    Check(Status(groups) == "ok" && data(groups).value("level") == "searches" &&
          data(groups).value("count").toInt() == model->searches()->count() && !model->historyShown() &&
          Status(Send(local, QStringLiteral("select history result 1"))) == "blocked",
          "a search group was mistaken for a restart");
    const auto groupKey = model->searches()->get(0).value("key").toString();
    QSignalSpy opened(&local, &LocalControl::uiAction);
    Check(Status(Send(local, QStringLiteral("open history search 1"))) == "accepted" && opened.size() == 1 &&
          opened.first().at(1).toMap().value("key").toString() == groupKey &&
          opened.first().at(1).toMap().value("group").toBool(), "opened a different History search");
    model->setSearch(groupKey);
    Check(Until([&] { return !model->readingRows() && model->count() > 0; }),
          "explicit History search has no saved restart rows");
    Check(Status(Send(local, QStringLiteral("open history search 1"))) == "blocked",
          "a restart was mistaken for its group");
    const auto hl = Send(local, QStringLiteral("list saved results"));
    Check(data(hl).value("level") == "results", "open search must list its restarts, not all searches");
    Check(model && Status(hl) == "ok" && data(hl).value("count").toInt() == model->count() && model->count() > 0,
          "history listing differs from the History model");
    std::cout << "history: " << hl.value("message").toString().left(160).toStdString() << '\n';

    // viewer.select_run: a run by its name in the live run list.
    const auto runs = viewer.runOptions();
    const auto shown = viewer.selectedRunId();
    QVariantMap otherRun;
    for (const auto &r : runs) if (r.toMap().value("id").toString() != shown) { otherRun = r.toMap(); break; }
    if (!otherRun.isEmpty()) {
        const auto sr = Send(local, QStringLiteral("show the ") + otherRun.value("name").toString().toLower() + QStringLiteral(" run"));
        Check(Status(sr) == "ok" && viewer.selectedRunId() == otherRun.value("id").toString(), "run not selected");
        viewer.setSelectedRunId(shown);
    }
    Check(Status(Send(local, QStringLiteral("show the imaginary run"))) == "blocked" && viewer.selectedRunId() == shown,
          "unknown run selected something");
    std::cout << "runs: " << runs.size() << " (" << shown.toStdString() << ")\n";

    // results.copy_best: the clipboard gets exactly the current best.
    if (auto *const clipboard = QGuiApplication::clipboard()) {
        clipboard->clear();
        const auto cb = Send(local, QStringLiteral("copy the best inputs"));
        Check(Status(cb) == "ok" && clipboard->text() == search.bestInputsText(), "clipboard is not the current best");
    }

    // search.restart_every / search.restarts_off: reviewed setup edits.
    const auto er = review(QStringLiteral("restart the search every five minutes"));
    Check(Status(confirm(er)) == "ok" && search.autoRestartTimeEnabled() && search.autoRestartDuration() == "00:05:00",
          "restart time not applied");
    Check(Status(Send(local, QStringLiteral("restart every 5 minutes"))) == "ok", "same restart time was not a no-op");
    Check(!ParseLocalIntent(QStringLiteral("restart every 5 seconds"), reason) &&
          !ParseLocalIntent(QStringLiteral("restart every 5 minutes and start the search"), reason), "bad restart accepted");
    const auto off = review(QStringLiteral("turn off automatic restarts"));
    Check(Status(confirm(off)) == "ok" && !search.autoRestarts(), "restarts stayed on");

    // tas.delete_inputs_between: whole lines in (from, to], one Undo.
    history.reset();
    const auto ranged = QStringLiteral("0.00 press up\n0.50 press left\n0.80 rel left\n0.90 press right\n");
    search.setBaseInputScript(ranged);
    history.reset();
    const auto db = review(QStringLiteral("delete inputs between 0.4 and 0.8 seconds"));
    Check(Status(confirm(db)) == "ok" && search.baseInputScript() == QStringLiteral("0.00 press up\n0.90 press right\n"),
          "range delete removed the wrong lines");
    Check(history.undo() && search.baseInputScript() == ranged, "range delete undo");
    const auto spokenRange = ParseLocalIntent(QStringLiteral("delete inputs between one and two seconds"), reason);
    Check(spokenRange && spokenRange->integer == 1000 && spokenRange->argument == "2000", "spoken range");
    Check(!ParseLocalIntent(QStringLiteral("delete inputs between 2 and 1 seconds"), reason), "reversed range accepted");
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    history.reset();

    // search.cancel_evaluation: only while one runs.
    Check(Status(Send(local, QStringLiteral("cancel the base evaluation"))) == "blocked", "cancel with nothing running");
    search.evaluateBase();
    if (search.evaluatingBase()) {
        const auto cancel = Send(local, QStringLiteral("cancel the base evaluation"));
        Check(Status(cancel) == "review" && search.evaluatingBase(), "cancel did not stop at review");
        Check(Status(local.confirm(Ticket(cancel))) == "accepted" && Until([&] { return !search.evaluatingBase(); }, 5000),
              "confirmed cancel did not stop the evaluation");
    }

    // search.set_option: one registered field of the strategy, target or pass N.
    {
        const auto snapshot = ReadActiveLocalOptionSnapshot(fixture.tabs());
        Check(snapshot.has_value(), "no option snapshot");
        const auto fields = [&](LocalOptionOwner owner, int pass) {
            LocalOptionQuery q;
            q.owner = owner;
            q.ownerIdOrLabel = owner == LocalOptionOwner::Strategy ? snapshot->strategyId
                             : owner == LocalOptionOwner::Target ? snapshot->targetId
                             : snapshot->passes.value(pass - 1).toMap().value("id").toString();
            if (pass) q.oneBasedPass = pass;
            return DiscoverLocalOptions(*snapshot, q).fields;
        };
        int tried = 0;
        for (const auto &[owner, phrase, pass] : std::initializer_list<std::tuple<LocalOptionOwner, const char *, int>>{
                 {LocalOptionOwner::Strategy, "strategy", 0}, {LocalOptionOwner::Target, "target", 0},
                 {LocalOptionOwner::ModifierPass, "pass 1", 1}}) {
            for (const auto &field : fields(owner, pass)) {
                if (field.label.isEmpty() || field.key == QLatin1String("maxTimeMode")) continue;
                QString value;
                const auto current = field.configured.value_or(field.nativeDefault.value_or(QString()));
                if (field.kind == LocalOptionValueKind::Boolean) value = current == QLatin1String("true") ? "off" : "on";
                else if (field.kind == LocalOptionValueKind::TargetClockMs || field.kind == LocalOptionValueKind::InputClockMs ||
                         field.kind == LocalOptionValueKind::MillisecondDuration) {
                    if (current.toLongLong() == 100) continue;
                    value = "0.1 seconds";
                } else continue;
                const auto text = QStringLiteral("set %1 option %2 to %3").arg(QLatin1String(phrase), field.label.toLower(), value);
                const auto before = search.setup()->values();
                const auto effective = [&] {
                    return QVariantList{search.searchAlgorithmSettings(), search.evaluationTargetSettings(), search.modifierPasses()};
                };
                const auto was = effective();
                history.reset();
                const auto r = Send(local, text);
                if (Status(r) == QLatin1String("blocked")) {
                    std::cout << "option refused: " << text.toStdString() << " -> " << r.value("message").toString().toStdString() << '\n';
                    continue;
                }
                Check(Status(r) == "review", "option edit did not stop at review");
                const auto done = confirm(r);
                if (Status(done) == QLatin1String("blocked")) {
                    // Rejected by the app's own validation: must leave nothing behind.
                    Check(effective() == was, "a refused option value stayed");
                    std::cout << "option rejected: " << text.toStdString() << " -> " << done.value("message").toString().toStdString() << '\n';
                    continue;
                }
                Check(Status(done) == "ok" && effective() != was, "option not applied");
                // (Undo may store a factory default explicitly; the effective values must match.)
                Check(history.undo() && effective() == was, "option undo did not restore the setup");
                Q_UNUSED(before);
                std::cout << "option: " << text.toStdString() << '\n';
                ++tried;
                break;
            }
        }
        Check(tried >= 2, "fewer than two owners had a settable option");
        QString why;
        Check(!ParseLocalIntent(QStringLiteral("set strategy option build on best to purple"), why) &&
              !ParseLocalIntent(QStringLiteral("set pass zero option window start to 1"), why), "bad option value or pass accepted");
        const auto spoken = ParseLocalIntent(QStringLiteral("set pass one option window start to half a second"), why);
        Check(!spoken || (spoken->integer == 1 && spoken->action == LocalAction::SetOption), "spoken pass option");
        Check(Status(Send(local, QStringLiteral("set strategy option no such field to 3"))) == "blocked", "unknown field");
        // "bruteforce" is not speakable; its split form reaches the same field
        // (Tree search's "Basic bruteforce workers (multi-threaded CPU)").
        const auto strategyBefore = search.searchAlgorithmId();
        search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kTreeSearchId));
        const auto split = Send(local, QStringLiteral("set strategy option basic brute force workers to 1"));
        if (Status(split) != QLatin1String("review") && Status(split) != QLatin1String("ok"))
            std::cerr << "split field: " << split.value("message").toString().toStdString() << '\n';
        Check(Status(split) == "review" || Status(split) == "ok", "a split compound field name did not resolve");
        local.cancel();
        search.setSearchAlgorithmId(strategyBefore);
    }

    // viewer.camera, replay.open_picker, analysis.preview_attempts / attempt_preview
    {
        QSignalSpy ui(&local, &LocalControl::uiAction);
        const auto cams = viewer.carCameras();
        for (int preset = 1; preset <= 3; ++preset) {
            const char *const words[]{"", "far camera", "near camera", "use the internal camera"};
            const auto cr = Send(local, QString::fromLatin1(words[preset]));
            if (cams.contains(preset)) {
                Check(Status(cr) == "ok" && viewer.cameraPreset() == preset && !ui.isEmpty() &&
                      ui.last().value(0).toString() == "viewer.camera", "camera preset not applied");
            } else {
                Check(Status(cr) == "blocked", "a missing car camera was accepted");
            }
        }
        const auto before = ui.size();
        const auto op = Send(local, QStringLiteral("open a map or replay"));
        Check(Status(op) == "accepted" && ui.size() == before, "the blocking picker opened inside the command");
        Check(Until([&] { return ui.size() == before + 1; }, 2000) && ui.last().value(0).toString() == "replay.open_picker",
              "picker not requested after the command returned");
        auto *const preview = fixture.tabs().attemptPreview();
        Check(preview != nullptr, "no attempt preview object");
        const bool wasOn = preview->property("enabled").toBool();
        Check(Status(Send(local, wasOn ? QStringLiteral("turn off attempt preview") : QStringLiteral("turn on attempt preview"))) == "ok" &&
              preview->property("enabled").toBool() != wasOn, "preview toggle");
        preview->setProperty("enabled", true);
        {
            const bool settled = Until([&] { return !preview->property("working").toBool() && preview->property("attempts").toInt() > 0; }, 15000);
            const auto ap = Send(local, QStringLiteral("show attempt preview"));
            std::cout << "attempt preview: " << Status(ap).toStdString() << " " << ap.value("message").toString().toStdString() << '\n';
            Check(!settled || (Status(ap) == "ok" &&
                  data(ap).value("attempts").toInt() == preview->property("attempts").toInt()), "preview read differs from the preview");
        }
        preview->setProperty("enabled", wasOn);
    }

    // setups.list / setups.save / setups.use, comparison and packs pickers
    {
        auto *const library = qobject_cast<SetupLibrary *>(fixture.tabs().setups());
        Check(library != nullptr, "no setup library");
        const auto listed = Send(local, QStringLiteral("list setups"));
        Check(Status(listed) == "ok" && data(listed).value("count").toInt() == library->menuSetups().size(), "setup list");
        const auto before = library->setups().size();
        const auto sv = review(QStringLiteral("save this setup as night test"));
        Check(Status(confirm(sv)) == "ok" && library->setups().size() == before + 1, "setup not saved");
        Check(Status(Send(local, QStringLiteral("save this setup as night test"))) == "blocked", "duplicate setup name");
        // Change the tab, then use the saved setup: back to the saved state, one Undo.
        const auto savedAlgorithm = search.searchAlgorithmId();
        QString other;
        for (const auto &o : search.searchAlgorithmOptions())
            if (o.toMap().value("id").toString() != savedAlgorithm) { other = o.toMap().value("id").toString(); break; }
        search.setSearchAlgorithmId(other);
        history.reset();
        const auto use = review(QStringLiteral("use the night test setup"));
        Check(Status(confirm(use)) == "ok" && search.searchAlgorithmId() == savedAlgorithm, "saved setup not applied");
        Check(history.undo() && search.searchAlgorithmId() == other, "setup use undo");
        search.setSearchAlgorithmId(savedAlgorithm);
        Check(Status(Send(local, QStringLiteral("use the imaginary setup"))) == "blocked", "unknown setup used");
        QSignalSpy ui(&local, &LocalControl::uiAction);
        Check(Status(Send(local, QStringLiteral("set the packs folder"))) == "accepted" &&
              Until([&] { return ui.size() == 1; }, 2000) && ui.last().value(0).toString() == "settings.packs_picker", "packs picker");
        Check(Status(Send(local, QStringLiteral("choose the results folder"))) == "accepted" &&
              Until([&] { return ui.size() == 2; }, 2000) && ui.last().value(0).toString() == "settings.results_picker",
              "results folder picker");
        ui.removeLast();
        Check(Status(Send(local, QStringLiteral("compare with a replay"))) == "accepted" &&
              Until([&] { return ui.size() == 2; }, 2000) && ui.last().value(0).toString() == "replay.compare_picker", "comparison picker");
        Check(Status(Send(local, QStringLiteral("remove the comparison car"))) == "ok", "no comparison is not an error");
    }

    // settings.improvement_sound, viewer.drive_start / drive_stop, history.use_setup (no row selected here)
    {
        const auto sound = AppPreferences::Instance().improvementSound();
        const auto want = sound == QLatin1String("every") ? QStringLiteral("turn off the improvement sound")
                                                          : QStringLiteral("play a sound on every improvement");
        const auto sr = review(want);
        Check(Status(confirm(sr)) == "ok" && AppPreferences::Instance().improvementSound() != sound, "sound not changed");
        AppPreferences::Instance().setImprovementSound(sound);
        Check(Status(Send(local, QStringLiteral("start driving"))) == "ok" && viewer.manualDriving(), "drive did not start");
        Check(Status(Send(local, QStringLiteral("set search end to 2 seconds"))) == "blocked", "edit allowed while driving");
        {
            // viewer.rewind while driving: the drive stays, the race goes back.
            const qint64 before = viewer.timeMs();
            const auto rw = Send(local, before >= 500 ? QStringLiteral("rewind 0.5 seconds") : QStringLiteral("rewind 10 ms"));
            const qint64 want = std::max<qint64>(0, before - (before >= 500 ? 500 : 10));
            Check((Status(rw) == "ok" && data(rw).value("time_ms").toLongLong() == want && viewer.manualDriving()) ||
                      (before == 0 && Status(rw) == "ok"), "rewind while driving");
        }
        Check(Status(Send(local, QStringLiteral("stop driving"))) == "ok" && !viewer.manualDriving(), "drive did not stop");
        for (const char *row : {"use the setup of the selected history result", "make the selected history result the base",
                                 "share the selected history run", "copy the selected history inputs"})
            Check(Status(Send(local, QString::fromLatin1(row))) == "blocked", "a History row action ran without a selected row");
    }

    // tas.shift_inputs_after: whole lines after the time move; one Undo.
    {
        history.reset();
        const auto script = QStringLiteral("0.00 press up\n0.50 press left\n0.80 rel left\n");
        search.setBaseInputScript(script);
        history.reset();
        const auto sh = review(QStringLiteral("shift inputs after 0.6 seconds by 0.1 seconds"));
        Check(Status(confirm(sh)) == "ok", "shift not applied");
        const auto moved = forevertas::ParseInputScript(search.baseInputScript().toStdString());
        std::vector<std::int64_t> times;
        for (const auto &c : moved.commands) times.push_back(c.userTimeMs);
        std::sort(times.begin(), times.end());
        Check(moved && times == std::vector<std::int64_t>{0, 500, 900}, "shift moved the wrong inputs");
        Check(history.undo() && search.baseInputScript() == script, "shift undo");
        Check(Status(Send(local, QStringLiteral("shift inputs after 0.6 seconds by -0.3 seconds"))) == "blocked" &&
              Status(Send(local, QStringLiteral("shift inputs after 0.3 seconds by -0.3 seconds"))) == "blocked" &&
              search.baseInputScript() == script, "a shift onto/before the time or onto another input was accepted");
        const auto spoken = ParseLocalIntent(QStringLiteral("shift inputs after one second by minus fifty milliseconds"), reason);
        Check(spoken && spoken->action == LocalAction::ShiftInputs && spoken->integer == 1000 && spoken->argument == "-50",
              "spoken shift");
        search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
        history.reset();
    }
    // analysis.debug_start / debug_stop
    {
        const auto ds = Send(local, QStringLiteral("start debugging"));
        if (Status(ds) == "ok") {
            Check(viewer.simulationDebugger()->active(), "debugger not active");
            Check(Status(Send(local, QStringLiteral("set search end to 2 seconds"))) == "blocked", "edit while debugging");
            Check(Status(Send(local, QStringLiteral("stop debugging"))) == "ok" &&
                  !viewer.simulationDebugger()->active(), "debugger not closed");
        } else {
            std::cout << "debugger refused here: " << ds.value("message").toString().toStdString() << '\n';
            Check(!viewer.simulationDebugger()->active(), "refused debugger left active");
        }
    }

    // tabs.new / duplicate / close, share codes
    {
        auto &tabs = fixture.tabs();
        const int count = tabs.count();
        Check(Status(Send(local, QStringLiteral("open a new tab"))) == "ok" && tabs.count() == count + 1, "new tab");
        const auto close = Send(local, QStringLiteral("close this tab"));
        Check(Status(close) == "review" && tabs.count() == count + 1, "close did not stop at review");
        Check(Status(local.confirm(Ticket(close))) == "ok" && tabs.count() == count, "close not applied");
        if (tabs.count() == 1)
            Check(Status(Send(local, QStringLiteral("close this tab"))) == "blocked", "closed the only tab");
        auto *const clipboard = QGuiApplication::clipboard();
        if (clipboard) clipboard->clear();
        Check(Status(Send(local, QStringLiteral("copy the settings code"))) == "ok" &&
              (!clipboard || !clipboard->text().isEmpty()), "settings code not copied");
        const auto rc = Send(local, QStringLiteral("copy the run code"));
        Check(Status(rc) == "accepted" || Status(rc) == "blocked", "run code request");
        if (Status(rc) == "accepted" && clipboard) {
            const auto before = clipboard->text();
            const bool ready = Until([&] { return clipboard->text() != before && !clipboard->text().isEmpty(); }, 20000);
            std::cout << "run code: " << (ready ? "copied" : "not ready") << '\n';
        }
    }

    // search.condition / clear_condition, randomize_seeds, set_backend
    {
        history.reset();
        search.setConditionScript(QStringLiteral("y > 10"));
        history.reset();
        const auto cr = Send(local, QStringLiteral("show the condition"));
        Check(Status(cr) == "ok" && cr.value("message").toString().contains("y > 10"), "condition read");
        const auto cc = review(QStringLiteral("clear the condition"));
        Check(Status(confirm(cc)) == "ok" && search.conditionScript().isEmpty(), "condition not cleared");
        Check(history.undo() && search.conditionScript() == QLatin1String("y > 10"), "condition undo");
        search.setConditionScript(QString());
        history.reset();
        const bool seeds = search.randomizeSeedsOnStart();
        const auto rs = review(seeds ? QStringLiteral("keep the same seeds") : QStringLiteral("randomize seeds on start"));
        Check(Status(confirm(rs)) == "ok" && search.randomizeSeedsOnStart() != seeds, "seed choice not applied");
        Check(history.undo() && search.randomizeSeedsOnStart() == seeds, "seed undo");
        history.reset();
        const auto backend = search.simulationBackendId();
        const auto wanted = backend == QLatin1String("reference") ? QStringLiteral("use the optimized c p u simulation")
                                                                  : QStringLiteral("use the reference simulation");
        const auto sb = review(wanted);
        Check(Status(confirm(sb)) == "ok" && search.simulationBackendId() != backend, "backend not applied");
        Check(history.undo() && search.simulationBackendId() == backend, "backend undo");
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        history.reset();
    }

    // tas.branch_here / new_from_start / save_setup, tabs.rename
    {
        auto &tabs = fixture.tabs();
        const int count = tabs.count();
        const auto sourceTas = search.tas()->id();
        // Approving applies exactly what was reviewed: a branch reviewed at
        // one time is stale once the playhead moved.
        viewer.setTimeMs(300);
        const auto moved = Send(local, QStringLiteral("branch a new tas here"));
        Check(Status(moved) == "review", "first branch review");
        viewer.setTimeMs(400);
        Check(Status(local.confirm(Ticket(moved))) == "stale" && tabs.count() == count,
              "a branch applied at a different time than reviewed");
        Check(Status(Send(local, QStringLiteral("go to 0.50"))) == "ok", "seek for branch");
        const auto br = Send(local, QStringLiteral("branch a new tas here"));
        Check(Status(br) == "review" && tabs.count() == count, "branch did not stop at review");
        Check(Status(local.confirm(Ticket(br))) == "ok" && tabs.count() == count + 1 &&
              tabs.current()->tas()->id() != sourceTas, "branch did not open a new TAS");
        Check(Until([&] { return !tabs.current()->viewer()->loading(); }, 20000), "branched tab did not load");
        const auto rn = Send(local, QStringLiteral("rename this tab to speed test"));
        Check(Status(rn) == "review" && Status(local.confirm(Ticket(rn))) == "ok" &&
              tabs.current()->name() == QLatin1String("speed test"), "tab rename");
        const auto tr = Send(local, QStringLiteral("rename the tas to night run"));
        Check(Status(tr) == "review" && Status(local.confirm(Ticket(tr))) == "ok" &&
              tabs.current()->tas()->name() == QLatin1String("night run"), "TAS rename");
        const auto st = Send(local, QStringLiteral("save the setup to the tas"));
        Check(Status(st) == "review" && Status(local.confirm(Ticket(st))) == "ok", "setup to TAS");
        const auto fs = Send(local, QStringLiteral("make a new tas from the start"));
        Check(Status(fs) == "review" && Status(local.confirm(Ticket(fs))) == "ok" && tabs.count() == count + 2,
              "new TAS from start");
        tabs.closeTab(tabs.currentIndex());
        tabs.closeTab(tabs.currentIndex());
        Check(tabs.count() == count, "could not close the test tabs");
    }

    // app.show_panel / hide_panel / hide_all_panels / reset_layout (no window: accepted, window does it)
    {
        QSignalSpy ui(&local, &LocalControl::uiAction);
        const auto sp = Send(local, QStringLiteral("show the history panel"));
        Check(Status(sp) == "accepted" && ui.last().value(0).toString() == "app.show_panel" &&
              ui.last().value(1).toMap().value("panel") == "history", "show panel request");
        Check(!ParseLocalIntent(QStringLiteral("show the imaginary panel"), reason), "unknown panel parsed");
        Check(Status(Send(local, QStringLiteral("show the conditions panel"))) == "accepted" &&
              ui.last().value(1).toMap().value("panel") == "conditions", "show the Conditions panel request");
        const auto hp = ParseLocalIntent(QStringLiteral("hide all panels"), reason);
        Check(hp && hp->action == LocalAction::HideAllPanels && hp->integer == 1, "hide all panels parse");
        Check(Status(Send(local, QStringLiteral("export a video"))) == "accepted" &&
              ui.last().value(0).toString() == "results.video_export", "video export request");
        Check(Status(Send(local, QStringLiteral("use still highlights"))) == "accepted" &&
              ui.last().value(1).toMap().value("mode").toInt() == 1, "cue mode request");
        const auto rl = Send(local, QStringLiteral("reset the layout"));
        Check(Status(rl) == "review" && Status(local.confirm(Ticket(rl))) == "accepted", "reset layout review");
    }

    // tas.list / tas.open (after the branch above there are two TASes on this map)
    {
        auto &tabs = fixture.tabs();
        const auto listed = Send(local, QStringLiteral("list every tas"));
        const int count = data(listed).value("count").toInt();
        Check(Status(listed) == "ok" && count >= 2, "TAS list");
        const auto mine = search.tas()->id();
        const auto all = tabs.library().tasesForMap(search.tas()->mapKey());
        const int other = all.at(0) == search.tas() ? 2 : 1;
        const int tabCount = tabs.count();
        const auto op = Send(local, QStringLiteral("open tas %1").arg(other));
        Check(Status(op) == "review" && tabs.count() == tabCount, "TAS open did not stop at review");
        Check(Status(local.confirm(Ticket(op))) == "ok" && tabs.count() == tabCount + 1 &&
              tabs.current()->tas()->id() != mine, "TAS not opened in a new tab");
        tabs.closeTab(tabs.currentIndex());
        Check(Status(Send(local, QStringLiteral("open tas 99"))) == "blocked", "a missing TAS number opened");
    }

    // tas.inputs_between
    {
        search.setBaseInputScript(QStringLiteral("0.00 press up\n0.50 press left\n0.80 rel left\n1.20-1.40 press right\n"));
        const auto r = Send(local, QStringLiteral("show inputs from 0.4 to 1.3 seconds"));
        Check(Status(r) == "ok" && data(r).value("count").toInt() == 3 &&
              data(r).value("lines").toStringList().contains("1.20-1.40 press right"), "inputs in a range");
        const auto spoken = ParseLocalIntent(QStringLiteral("show inputs from five to six seconds"), reason);
        Check(spoken && spoken->action == LocalAction::InputsBetween && spoken->integer == 5000 && spoken->argument == "6000",
              "spoken input range");
        Check(Status(Send(local, QStringLiteral("show inputs from 9 to 10 seconds"))) == "ok", "empty range read");
        search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
        history.reset();
    }

    // passes.set_range, search.restart_after_attempts / restart_on_stall, history.select (no window: accepted)
    {
        history.reset();
        const auto before = search.modifierPasses();
        if (before.size() < 2) { search.addModifierPass(search.modifierOptions().value(0).toMap().value("id").toString()); history.reset(); }
        const auto passes = search.modifierPasses();
        const auto pr = review(QStringLiteral("disable passes 1 to 2"));
        Check(Status(confirm(pr)) == "ok" && !search.modifierPasses().value(0).toMap().value("enabled", true).toBool() &&
              !search.modifierPasses().value(1).toMap().value("enabled", true).toBool(), "pass range not applied");
        Check(history.undo() && search.modifierPasses() == passes, "pass range is one undo");
        Check(Status(Send(local, QStringLiteral("disable passes 1 to 99"))) == "blocked", "range beyond Passes accepted");
        Check(!ParseLocalIntent(QStringLiteral("disable passes 3 to 2"), reason), "reversed range parsed");
        const auto ra = review(QStringLiteral("restart the search after 1000 attempts"));
        Check(Status(confirm(ra)) == "ok" && search.autoRestartAttemptsEnabled() && search.autoRestartAttempts() == "1000",
              "attempts limit");
        const auto rs = review(QStringLiteral("restart the search after 2 minutes without improvement"));
        Check(Status(confirm(rs)) == "ok" && search.autoRestartStallEnabled() && search.autoRestartStall() == "00:02:00",
              "stall limit");
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        // The intervening new tab and TAS switch intentionally dismissed
        // the search detail. Re-open the exact same group, not a row of
        // the new search list that merely has the same position.
        Check(Until([&] { return model->prepareLocalListing() &&
                                  model->searches()->indexOfKey(groupKey) >= 0; }, 8000),
              "the original search is missing on return to its map");
        model->setSearch(groupKey);
        Check(Until([&] { return !model->readingRows() && model->count() > 0; }, 8000),
              "the reopened group has no saved rows");
        QSignalSpy ui(&local, &LocalControl::uiAction);
        const auto hs = Send(local, QStringLiteral("select history result 1"));
        Check(Status(hs) == "accepted" && ui.last().value(0).toString() == "history.select", "History row selection request");
        Check(Status(Send(local, QStringLiteral("select history result 99"))) == "blocked", "a missing History row selected");
        history.reset();
    }

    // app.undo_voice_edit / redo_voice_edit: only the last registry edit, only if nothing else changed since.
    {
        history.reset();
        const auto strategy = search.searchAlgorithmId();
        QString other;
        for (const auto &o : search.searchAlgorithmOptions())
            if (o.toMap().value("id").toString() != strategy) { other = o.toMap().value("label").toString(); break; }
        const auto set = review(QStringLiteral("set strategy to ") + other.toLower());
        Check(Status(confirm(set)) == "ok" && search.searchAlgorithmId() != strategy, "strategy for undo");
        const auto changed = search.searchAlgorithmId();
        Check(Status(Send(local, QStringLiteral("undo that"))) == "ok" && search.searchAlgorithmId() == strategy, "undo that");
        Check(Status(Send(local, QStringLiteral("undo that"))) == "blocked", "a second undo went further back");
        Check(Status(Send(local, QStringLiteral("redo that"))) == "ok" && search.searchAlgorithmId() == changed, "redo that");
        // Another edit in between: the voice undo refuses rather than undo it.
        search.setSimulationHorizonMs(QStringLiteral("1500"));
        QTest::qWait(50);
        Check(Status(Send(local, QStringLiteral("undo that"))) == "blocked" && search.simulationHorizonMs() == "1500" &&
              search.searchAlgorithmId() == changed, "voice undo reached past another edit");
        // A confirmed change made on one tab must never undo a different
        // tab's history. A fresh command is needed to address the new tab.
        search.setSearchAlgorithmId(strategy);
        history.reset();
        const auto applied = review(QStringLiteral("set strategy to ") + other.toLower());
        Check(Status(confirm(applied)) == "ok" && search.searchAlgorithmId() == changed, "voice edit on source tab");
        const int sourceIndex = fixture.tabs().currentIndex();
        const int destIndex = fixture.tabs().newTab();
        const auto destSettings = fixture.tabs().current()->setup()->values();
        Check(Status(Send(local, QStringLiteral("undo that"))) == "blocked" &&
              fixture.tabs().current()->setup()->values() == destSettings && search.searchAlgorithmId() == changed,
              "voice undo crossed tab ownership");
        fixture.tabs().setCurrentIndex(sourceIndex);
        fixture.tabs().closeTab(destIndex);
        search.setSimulationHorizonMs(QStringLiteral("1000"));
        search.setSearchAlgorithmId(strategy);
        history.reset();
    }

    // tas.delete_inputs_at / tas.change_input
    {
        history.reset();
        const auto script = QStringLiteral("0.00 press up\n1.20 steer 30000\n1.20 press left\n1.50 steer 0\n2.00-2.50 press right\n");
        search.setBaseInputScript(script);
        history.reset();
        const auto ch = review(QStringLiteral("change the steer at 1.2 seconds to 20000"));
        Check(Status(confirm(ch)) == "ok" && search.baseInputScript().contains(QStringLiteral("\n1.20 steer 20000\n")) &&
              search.baseInputScript().count(u'\n') == script.count(u'\n'), "analog value not changed in place");
        Check(history.undo() && search.baseInputScript() == script, "change undo");
        const auto spoken = ParseLocalIntent(QStringLiteral("change the steer at one point two seconds to minus twenty thousand"), reason);
        Check(spoken && spoken->action == LocalAction::ChangeInput && spoken->integer == 1200 && spoken->argument == "steer:-20000",
              "spoken analog change");
        Check(Status(Send(local, QStringLiteral("change the gas at 1.2 seconds to 100"))) == "blocked" &&
              Status(Send(local, QStringLiteral("change the steer at 3 seconds to 100"))) == "blocked", "no matching line accepted");
        const auto da = review(QStringLiteral("delete the inputs at 1.2 seconds"));
        Check(Status(confirm(da)) == "ok" && search.baseInputScript() == QStringLiteral("0.00 press up\n1.50 steer 0\n2.00-2.50 press right\n"),
              "inputs at a time not deleted");
        Check(history.undo() && search.baseInputScript() == script, "delete-at undo");
        Check(Status(Send(local, QStringLiteral("delete the inputs at 2.5 seconds"))) == "blocked", "split a held range");
        search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
        history.reset();
    }

    // settings.time_unit / settings.toggle
    {
        auto &display = DurationDisplay::Instance();
        const auto unit = display.unit();
        const auto other = unit == QLatin1String("ms") ? QStringLiteral("show times in seconds") : QStringLiteral("show times in milliseconds");
        Check(Status(Send(local, other)) == "ok" && display.unit() != unit, "time unit");
        display.setUnit(unit);
        auto &preferences = AppPreferences::Instance();
        const bool numbers = preferences.checkpointNumbers();
        Check(Status(Send(local, numbers ? QStringLiteral("hide checkpoint numbers") : QStringLiteral("show checkpoint numbers"))) == "ok" &&
              preferences.checkpointNumbers() != numbers, "checkpoint numbers toggle");
        preferences.setCheckpointNumbers(numbers);
        const bool eco = preferences.ecoMode();
        Check(Status(Send(local, eco ? QStringLiteral("turn off eco mode") : QStringLiteral("turn on eco mode"))) == "ok" &&
              preferences.ecoMode() != eco, "eco mode toggle");
        preferences.setEcoMode(eco);
        Check(!ParseLocalIntent(QStringLiteral("turn on warp drive"), reason), "unknown preference parsed");
    }

    // search.setup_summary / passes.describe
    {
        const auto sum = Send(local, QStringLiteral("summarize the setup"));
        Check(Status(sum) == "ok" && data(sum).value("strategy") == search.searchAlgorithmId() &&
              data(sum).value("passes").toInt() == search.modifierPasses().size(), "setup summary");
        const auto dp = Send(local, QStringLiteral("describe pass 1"));
        Check(Status(dp) == "ok" && data(dp).value("id") == search.modifierPasses().value(0).toMap().value("id") &&
              data(dp).value("fields").toInt() > 0, "pass description");
        std::cout << "pass 1: " << dp.value("message").toString().left(120).toStdString() << '\n';
        Check(Status(Send(local, QStringLiteral("describe pass 99"))) == "blocked", "missing pass described");
    }
    // viewer.trajectory
    {
        const auto run = viewer.selectedRunId();
        if (viewer.hasTrajectoryForRun(run)) {
            const bool shown = viewer.trajectoryVisibleForRun(run);
            Check(Status(Send(local, shown ? QStringLiteral("hide the trajectory") : QStringLiteral("show the trajectory"))) == "ok" &&
                  viewer.trajectoryVisibleForRun(run) != shown, "trajectory toggle");
            viewer.setTrajectoryVisibleForRun(run, shown);
        } else {
            Check(Status(Send(local, QStringLiteral("show the trajectory"))) == "blocked", "trajectory without one");
        }
    }
    // map.whiteboard / map.drawings_visible
    {
        auto *const board = viewer.whiteboard();
        Check(board && Status(Send(local, QStringLiteral("start drawing"))) == "ok" && board->active(), "whiteboard on");
        Check(Status(Send(local, QStringLiteral("stop drawing"))) == "ok" && !board->active(), "whiteboard off");
        Check(Status(Send(local, QStringLiteral("hide the drawings"))) == "ok", "drawings without boards");
    }
    // viewer.rewind (not driving)
    {
        viewer.pause();
        viewer.setTimeMs(800);  // the fixture run is 1.0 s long
        const auto rw = Send(local, QStringLiteral("rewind 0.5 seconds"));
        Check(Status(rw) == "ok" && viewer.timeMs() == 300 && data(rw).value("time_ms").toLongLong() == 300, "rewind half a second");
        Check(Status(Send(local, QStringLiteral("go back 2 seconds"))) == "ok" && viewer.timeMs() == 0, "rewind clamps at the start");
        Check(Status(Send(local, QStringLiteral("rewind 1 second"))) == "ok" && viewer.timeMs() == 0, "rewind at the start");
        Check(Status(Send(local, QStringLiteral("rewind 0.005 seconds"))) != "ok", "unaligned rewind");
    }
    // search.restart_on_goal (typed-only)
    {
        const auto columns = search.restartGoalColumns();
        qInfo() << "restart goal columns:" << columns.size();
        const auto goal = Send(local, QStringLiteral("restart when the best reaches 12.5"));
        if (columns.isEmpty()) {
            Check(Status(goal) == "blocked" && !search.autoRestartGoalEnabled(), "goal on a target without columns");
        } else {
            Check(Status(confirm(goal)) == "ok" && search.autoRestartGoalEnabled() && search.autoRestartGoal() == "12.5",
                  "goal limit not applied");
            const auto label = columns.last().toMap().value("label").toString().toLower();
            const auto named = Send(local, QStringLiteral("restart when the best reaches 7 in the %1").arg(label));
            Check(Status(confirm(named)) == "ok" && search.autoRestartGoal() == "7" &&
                  search.autoRestartGoalColumn() == columns.last().toMap().value("index").toInt(), "goal column by name");
            Check(Status(Send(local, QStringLiteral("restart when the best reaches 7 in the imaginary"))) == "blocked",
                  "unknown goal column");
            search.setAutoRestartGoalEnabled(false);
        }
        Check(Status(Send(local, QStringLiteral("restart when the best reaches"))) != "ok", "goal without a value");
    }
    // results.folder (typed-only)
    {
        const auto rf = Send(local, QStringLiteral("where are results saved"));
        Check(Status(rf) == "ok" && data(rf).value("chosen").toBool() == AppPreferences::Instance().resultsFolderChosen() &&
              (!data(rf).value("chosen").toBool() || data(rf).value("folder").toString() == AppPreferences::Instance().resultsFolder()),
              "results folder answer");
    }
    // viewer.input_jump (typed-only)
    {
        search.setBaseInputScript(QStringLiteral("0.00 press up\n0.30 press left\n0.60 rel left\n"));
        QTest::qWait(300);
        viewer.setTimeMs(100);
        const auto nx = Send(local, QStringLiteral("go to the next input"));
        Check(Status(nx) == "ok" && viewer.timeMs() == 300 && data(nx).value("lines").toStringList().contains("0.30 press left"),
              "next input");
        Check(Status(Send(local, QStringLiteral("next input"))) == "ok" && viewer.timeMs() == 600, "second next input");
        Check(Status(Send(local, QStringLiteral("previous input"))) == "ok" && viewer.timeMs() == 300, "previous input");
        Check(Status(Send(local, QStringLiteral("go to the first input"))) == "ok" && viewer.timeMs() == 0, "first input");
        Check(Status(Send(local, QStringLiteral("previous input"))) == "blocked" && viewer.timeMs() == 0, "nothing before the first");
        Check(Status(Send(local, QStringLiteral("go to the last input"))) == "ok" && viewer.timeMs() == 600, "last input");
        search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
        history.reset();
    }
    // passes.duplicate / passes.reset / tabs.focus_name (typed-only)
    {
        history.reset();
        const auto passes = search.modifierPasses();
        search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("770"));
        history.reset();
        const auto changed = search.modifierPasses();
        const auto du = review(QStringLiteral("duplicate pass 1"));
        Check(Status(confirm(du)) == "ok" && search.modifierPasses().size() == changed.size() + 1, "pass not duplicated");
        const auto copy = search.modifierPasses().last().toMap();
        Check(copy.value("id") == changed.at(0).toMap().value("id") &&
              copy.value("settings").toMap().value("maxTimeMs").toString() == "770", "duplicate did not copy the settings");
        Check(history.undo() && search.modifierPasses() == changed, "duplicate is one undo");
        const auto rs = review(QStringLiteral("reset pass 1 to its defaults"));
        Check(Status(confirm(rs)) == "ok" &&
              search.modifierPasses().at(0).toMap().value("settings").toMap().value("maxTimeMs").toString() != "770" &&
              search.modifierPasses().at(0).toMap().value("settings").toMap().value("seed") ==
                  changed.at(0).toMap().value("settings").toMap().value("seed"), "reset changed the wrong fields");
        Check(history.undo() && search.modifierPasses() == changed, "reset is one undo");
        search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), passes.at(0).toMap().value("settings").toMap().value("maxTimeMs").toString());
        history.reset();
        auto &tabs = fixture.tabs();
        const int here = tabs.currentIndex();
        tabs.renameTab(here, QStringLiteral("alpha run"));
        const int other = tabs.newTab();
        Check(tabs.currentIndex() == other, "new tab not current");
        Check(Status(Send(local, QStringLiteral("switch to the alpha run tab"))) == "ok" && tabs.currentIndex() == here,
              "tab by name");
        Check(Status(Send(local, QStringLiteral("switch to the imaginary tab"))) == "blocked", "unknown tab name");
        tabs.closeTab(other);
        tabs.renameTab(here, QString());
        Check(tabs.currentIndex() == here, "test tab cleanup");
    }
    // passes.list_all / search.list_options
    {
        const auto pl = Send(local, QStringLiteral("list the passes"));
        Check(Status(pl) == "ok" && data(pl).value("count").toInt() == search.modifierPasses().size(), "pass list");
        const auto sl = Send(local, QStringLiteral("which strategies are there"));
        Check(Status(sl) == "ok" && data(sl).value("labels").toStringList().size() == search.searchAlgorithmOptions().size(), "strategy list");
        const auto tl = Send(local, QStringLiteral("which targets are there"));
        QStringList visibleTargets;
        for (const auto &row : search.evaluationTargetOptions()) {
            const auto o = row.toMap();
            if (o.value("id") != QStringLiteral("custom-volume-entry-time")) visibleTargets << o.value("label").toString();
        }
        Check(Status(tl) == "ok" && data(tl).value("labels").toStringList() == visibleTargets,
              "target list matches every visible tile in order, not the hidden polygon evaluator");
    }
    // app.examples_about
    {
        const auto ex = Send(local, QStringLiteral("what can i say about passes"));
        const auto list = data(ex).value("examples").toStringList();
        Check(Status(ex) == "ok" && list.size() >= 3 && list.contains("disable pass 2"), "examples about passes");
        for (const auto &e : list) Check(ParseLocalIntent(e, reason).has_value(), "an offered example does not parse");
        // Refused by the parser (invalid: not a help word) or by the examples (blocked).
        const auto zebras = Status(Send(local, QStringLiteral("what can i say about zebras")));
        Check(zebras == "blocked" || zebras == "invalid", "unknown topic answered");
    }
    // map.nearest_checkpoint: the same distances computed from the viewer's own data
    {
        const auto nc = Send(local, QStringLiteral("how far is the nearest checkpoint"));
        double best = -1;
        for (const auto &t : viewer.checkpointTriggers()) {
            const auto m = t.toMap();
            if (m.value("finish").toBool()) continue;
            const double d = (m.value("center").value<QVector3D>() - viewer.carPosition()).length();
            if (best < 0 || d < best) best = d;
        }
        Check(Status(nc) == "ok" && std::abs(data(nc).value("nearest_m").toDouble() - best) < 1e-6, "nearest checkpoint distance");
        std::cout << "nearest: " << nc.value("message").toString().toStdString() << '\n';
    }

    // app.available: context-evaluated examples, each one a parseable command.
    const auto avail = Send(local, QStringLiteral("what can i do here"));
    const auto examples = data(avail).value("examples").toStringList();
    Check(Status(avail) == "ok" && examples.contains("show car state") && examples.contains("keep the current best") &&
          examples.contains("undo the last base change") == search.canUndoBaseInputScript(), "available list ignores context");
    for (const auto &example : examples)
        if (!example.contains(u'…')) Check(ParseLocalIntent(example, reason).has_value(), "offered an unparseable example");
}

// Mirrors the cut rule (whole lines after the time; a line across it refuses).
[[maybe_unused]] bool InputsUpToForTest(const QString &base, qint64 afterMs, QString &kept, int &removed) {
    QStringList out;
    removed = 0;
    for (const QString &line : base.split(u'\n')) {
        const auto parsed = forevertas::ParseInputScript(line.toStdString());
        if (!parsed || parsed.commands.empty()) { out.append(line); continue; }
        bool before = false, after = false;
        for (const auto &command : parsed.commands) (command.userTimeMs > afterMs ? after : before) = true;
        if (before && after) return false;
        if (after) ++removed; else out.append(line);
    }
    kept = out.join(u'\n');
    return true;
}

#ifdef FOREVERTAS_LOCAL_VOICE
// Generated speech (Flite) through the real local recognizer into the real
// window on the stock A12 guide: a read, a guided view change, reviewed edits
// approved with Ctrl+Enter, one Undo each, and a retracted request.
void CheckRegistryVoice(const QString &packs, const QString &model, const QString &samples) {
    using namespace forevertas;
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *notice = FindVisual(window->contentItem(), QStringLiteral("localVoiceNotice"));
        auto *label = FindVisual(window->contentItem(), QStringLiteral("localVoiceReceipt"));
        auto *history = window->findChild<EditHistory *>(QStringLiteral("editHistory"));
        Check(bar && notice && label && history && !voice.ready(), "voice controls missing");
        AppPreferences::Instance().setPacksDirectory(packs);
        AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
        auto &guide = GuidedRun::Instance();
        guide.attach(nullptr, fixture.object(), nullptr);
        guide.start();
        Check(Until([&] { return !guide.opening(); }, 30000) && guide.active() && guide.problem().isEmpty(),
              "stock A12 guided fixture unavailable");
        auto &search = fixture.controller();
        auto &viewer = fixture.viewer();
        Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() >= 1900; }, 25000),
              "A12 viewer did not load");
        guide.close();
        viewer.pause();
        Check(QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(true))) &&
              Until([&] { return voice.ready() && !voice.preparing(); }, 12000), "cannot arm local Voice");
        double heardScore = 0;
        QObject observer;
        QObject::connect(&voice, &LocalVoice::proposed, &observer, [&](const QString &, double score) { heardScore = score; });
        const auto feed = [&](const char *name) {
            QFile file(QDir(samples).filePath(QString::fromLatin1(name) + QStringLiteral(".pcm")));
            Check(file.open(QFile::ReadOnly) && voice.beginStream(), "cannot start offline PCM");
            const auto body = file.readAll();
            QElapsedTimer clock;
            clock.start();
            for (qsizetype offset = 0; offset < body.size(); offset += 1280) {
                Check(voice.feedPcm(body.mid(offset, 1280)), "heard command ran behind");
                const auto target = std::min(body.size(), offset + 1280) / 32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1, target - clock.elapsed())));
            }
            voice.finish();
            Check(Until([&] { return !voice.finishing(); }, 4000), "offline speech did not finish");
            Until([&] { return bar->property("pendingReview").toBool() || bar->property("ticket").toString().isEmpty(); }, 9000);
            std::cout << name << " heard '" << bar->property("transcript").toString().toStdString() << "' score="
                      << heardScore << " reply='" << label->property("text").toString().toStdString() << "'\n";
        };
        const auto approve = [&] {
            Check(Until([&] { return bar->property("pendingReview").toBool(); }, 9000) &&
                  Until([&] { return bar->property("showReply").toBool(); }, 3000) && notice->isVisible(),
                  "spoken edit did not reach a shown review");
            QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
            Until([&] { return !bar->property("pendingReview").toBool(); }, 3000);
            std::cout << "  approved: '" << label->property("text").toString().toStdString() << "'\n";
        };

        // A read: the notice shows the frame the viewer draws.
        viewer.setTimeMs(5000);
        feed("car");
        Check(Until([&] { return label->property("text").toString().contains(QStringLiteral("km/h")); }, 3000) &&
              notice->isVisible(), "spoken car state was not answered");

        // A guided view change at the real camera buttons.
        if (viewer.carCameras().contains(2)) {
            viewer.setCameraPreset(1);
            feed("camera");
            Check(Until([&] { return viewer.cameraPreset() == 2; }, 9000), "spoken camera change not applied");
        }

        // Reviewed edits: nothing changes until Ctrl+Enter, then one Undo restores.
        history->reset();
        const auto strategy = search.searchAlgorithmId();
        feed("strategy");
        Check(search.searchAlgorithmId() == strategy, "strategy changed before approval");
        approve();
        Check(Until([&] { return search.searchAlgorithmId() == QString::fromLatin1(kTreeSearchId); }, 3000),
              "approved spoken strategy not applied");
        Check(history->undo() && search.searchAlgorithmId() == strategy, "strategy undo");

        history->reset();
        const auto passes = search.modifierPasses();
        Check(passes.size() >= 2 && passes.at(1).toMap().value("enabled", true).toBool(), "A12 guide has no enabled pass 2");
        feed("pass");
        Check(search.modifierPasses() == passes, "pass changed before approval");
        approve();
        Check(Until([&] { return !search.modifierPasses().value(1).toMap().value("enabled", true).toBool(); }, 3000),
              "approved spoken pass edit not applied");
        const auto afterPass = search.modifierPasses();
        feed("undo");
        Check(Until([&] { return search.modifierPasses() == passes; }, 3000), "spoken undo of the voice edit");
        feed("redo");
        Check(Until([&] { return search.modifierPasses() == afterPass; }, 3000), "spoken redo of the voice edit");
        Check(history->undo() && search.modifierPasses() == passes, "pass undo");

        history->reset();
        const auto base = search.baseInputScript();
        int removed = 0;
        QString expected;
        const bool cuttable = InputsUpToForTest(base, 5000, expected, removed);
        feed("cut");
        Check(search.baseInputScript() == base, "base changed before approval");
        if (cuttable && removed > 0) {
            approve();
            Check(Until([&] { return search.baseInputScript() == expected; }, 3000), "approved spoken cut not applied");
            Check(history->undo() && search.baseInputScript() == base, "cut undo");
        } else {
            Check(!bar->property("pendingReview").toBool(), "a refused cut offered a review");
        }

        const auto workers = AppPreferences::Instance().cpuWorkerCount();
        history->reset();
        feed("workers");
        approve();
        Check(Until([&] { return AppPreferences::Instance().cpuWorkerCount() == QLatin1String("2"); }, 3000),
              "approved worker count not applied");
        Check(history->undo() && AppPreferences::Instance().cpuWorkerCount() == workers, "workers undo");

        // A retracted request changes nothing and offers nothing.
        const auto setup = search.setup()->values();
        feed("retracted");
        QTest::qWait(400);
        Check(!bar->property("pendingReview").toBool() && search.setup()->values() == setup &&
              search.searchAlgorithmId() == strategy, "retracted speech acted");
        Q_UNUSED(popup);
        Q_UNUSED(trail);
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
struct RegistryVoice {
    QQuickWindow *window;
    QQuickItem *bar, *notice, *label;
    EditHistory *history;
    Fixture &fixture;
    std::function<void(const char *)> feed;
    std::function<void()> approve;
};

// The A12 guide in the real window with ordinary local Voice armed; `body`
// speaks generated PCM from `samples` through the real local recognizer.
void WithA12Voice(const QString &packs, const QString &model, const QString &samples,
                  const std::function<void(RegistryVoice &)> &body) {
    using namespace forevertas;
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *, QQuickItem *, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *notice = FindVisual(window->contentItem(), QStringLiteral("localVoiceNotice"));
        auto *label = FindVisual(window->contentItem(), QStringLiteral("localVoiceReceipt"));
        auto *history = window->findChild<EditHistory *>(QStringLiteral("editHistory"));
        Check(bar && notice && label && history && !voice.ready(), "voice controls missing");
        AppPreferences::Instance().setPacksDirectory(packs);
        AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
        auto &guide = GuidedRun::Instance();
        guide.attach(nullptr, fixture.object(), nullptr);
        guide.start();
        Check(Until([&] { return !guide.opening(); }, 30000) && guide.active() && guide.problem().isEmpty(),
              "stock A12 guided fixture unavailable");
        auto &viewer = fixture.viewer();
        Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() >= 1900; }, 25000),
              "A12 viewer did not load");
        guide.close();
        viewer.pause();
        Check(QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(true))) &&
              Until([&] { return voice.ready() && !voice.preparing(); }, 12000), "cannot arm local Voice");
        double heardScore = 0;
        QObject observer;
        QObject::connect(&voice, &LocalVoice::proposed, &observer, [&](const QString &, double score) { heardScore = score; });
        RegistryVoice v{window, bar, notice, label, history, fixture, {}, {}};
        v.feed = [&](const char *name) {
            QFile file(QDir(samples).filePath(QString::fromLatin1(name) + QStringLiteral(".pcm")));
            Check(file.open(QFile::ReadOnly) && voice.beginStream(), "cannot start offline PCM");
            const auto pcm = file.readAll();
            QElapsedTimer clock;
            clock.start();
            for (qsizetype offset = 0; offset < pcm.size(); offset += 1280) {
                Check(voice.feedPcm(pcm.mid(offset, 1280)), "heard command ran behind");
                const auto target = std::min(pcm.size(), offset + 1280) / 32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1, target - clock.elapsed())));
            }
            voice.finish();
            Check(Until([&] { return !voice.finishing(); }, 4000), "offline speech did not finish");
            Until([&] { return bar->property("pendingReview").toBool() || bar->property("ticket").toString().isEmpty(); }, 9000);
            QTest::qWait(150);
            std::cout << name << " heard '" << bar->property("transcript").toString().toStdString() << "' score="
                      << heardScore << " reply='" << label->property("text").toString().toStdString() << "'\n";
        };
        v.approve = [&] {
            Check(Until([&] { return bar->property("pendingReview").toBool(); }, 9000) &&
                  Until([&] { return bar->property("showReply").toBool(); }, 3000) && notice->isVisible(),
                  "spoken edit did not reach a shown review");
            QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
            Until([&] { return !bar->property("pendingReview").toBool(); }, 3000);
            QTest::qWait(150);
            std::cout << "  approved: '" << label->property("text").toString().toStdString() << "'\n";
        };
        body(v);
    });
}

// Setup edits by speech: target, option value, pass add/move/remove,
// restart limits, improvement sound, saved setups. Each approved with
// Ctrl+Enter; each undoable edit undone again.
void CheckRegistryVoice2(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        const auto effective = [&] {
            return QVariantList{search.searchAlgorithmId(), search.searchAlgorithmSettings(), search.evaluationTargetId(),
                                search.evaluationTargetSettings(), search.modifierPasses()};
        };
        const auto undoTo = [&](const QVariantList &was, const char *what) {
            Check(v.history->undo() && effective() == was, what);
        };
        // Start from another target so the spoken one is a real change.
        for (const auto &o : search.evaluationTargetOptions())
            if (o.toMap().value("id").toString() != QLatin1String("velocity")) {
                search.setEvaluationTargetId(o.toMap().value("id").toString());
                break;
            }
        auto was = effective();
        v.history->reset();
        v.feed("target");
        v.approve();
        Check(Until([&] { return search.evaluationTargetId() == QLatin1String("velocity"); }, 3000), "spoken target not applied");
        undoTo(was, "target undo");
        search.setEvaluationTargetId(QStringLiteral("velocity"));

        was = effective();
        v.history->reset();
        search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kBasicBruteForceSearchId));
        search.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"), QStringLiteral("true"));
        was = effective();
        v.history->reset();
        v.feed("option");
        v.approve();
        Check(Until([&] { return effective() != was; }, 3000), "spoken option not applied");
        undoTo(was, "option undo");

        was = effective();
        const auto count = search.modifierPasses().size();
        v.history->reset();
        v.feed("add");
        v.approve();
        Check(Until([&] { return search.modifierPasses().size() == count + 1; }, 3000), "spoken pass add not applied");
        v.feed("move");
        v.approve();
        Check(Until([&] { return search.modifierPasses().value(0) == was.value(4).toList().value(2); }, 3000),
              "spoken pass move not applied");
        v.feed("remove");
        v.approve();
        Check(Until([&] { return search.modifierPasses().size() == count; }, 3000), "spoken pass remove not applied");
        for (int i = 0; i < 3; ++i) Check(v.history->undo(), "pass edit undo step");
        Check(effective() == was, "three undos did not restore the passes");

        v.feed("restart");
        v.approve();
        Check(Until([&] { return search.autoRestartTimeEnabled() && search.autoRestartDuration() == "00:05:00"; }, 3000),
              "spoken restart time not applied");
        v.feed("restartsoff");
        v.approve();
        Check(Until([&] { return !search.autoRestarts(); }, 3000), "spoken restarts off not applied");

        const auto sound = AppPreferences::Instance().improvementSound();
        AppPreferences::Instance().setImprovementSound(QStringLiteral("off"));
        v.feed("sound");
        v.approve();
        Check(Until([&] { return AppPreferences::Instance().improvementSound() == QLatin1String("every"); }, 3000),
              "spoken sound preference not applied");
        AppPreferences::Instance().setImprovementSound(sound);

        auto *const library = qobject_cast<SetupLibrary *>(v.fixture.tabs().setups());
        const auto saved = library->setups().size();
        v.feed("savesetup");
        v.approve();
        Check(Until([&] { return library->setups().size() == saved + 1; }, 3000), "spoken setup save not applied");
        search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kTreeSearchId));
        v.history->reset();
        v.feed("usesetup");
        v.approve();
        Check(Until([&] { return search.searchAlgorithmId() != QLatin1String(forevertas::kTreeSearchId); }, 3000),
              "spoken setup use not applied");
        Check(v.history->undo() && search.searchAlgorithmId() == QLatin1String(forevertas::kTreeSearchId), "setup use undo");
    });
}

// Reads, base edits and view actions by speech.
void CheckRegistryVoice3(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        const auto said = [&] { return v.label->property("text").toString(); };
        v.feed("checkpoints");
        Check(Until([&] { return said().contains(QStringLiteral("checkpoint")); }, 3000), "spoken checkpoint list");
        v.feed("setups");
        Check(Until([&] { return said().contains(QStringLiteral("setups")); }, 3000), "spoken setup list");
        v.feed("nearest");
        Check(Until([&] { return said().contains(QStringLiteral(" m")); }, 3000), "spoken nearest checkpoint");
        v.feed("about");
        Check(Until([&] { return said().contains(QStringLiteral("pass")); }, 3000), "spoken examples about passes");
        v.feed("passlist");
        Check(Until([&] { return said().startsWith(QStringLiteral("1: ")); }, 3000), "spoken pass list");
        v.feed("strategies");
        Check(Until([&] { return said().contains(QStringLiteral("Tree search")); }, 3000), "spoken strategy list");
        v.feed("resultsfolder");
        Check(Until([&] { return said().contains(QStringLiteral("esults")) || said().contains(QStringLiteral("/")); }, 3000),
              "spoken results folder");
        {
            v.history->reset();
            const auto passes = search.modifierPasses();
            v.feed("duplicate");
            v.approve();
            Check(Until([&] { return search.modifierPasses().size() == passes.size() + 1; }, 3000), "spoken pass duplicate not applied");
            Check(v.history->undo() && search.modifierPasses() == passes, "spoken duplicate undo");
            const auto key = passes.value(0).toMap().value(QStringLiteral("settings")).toMap().contains(QStringLiteral("maxTimeMs"))
                                     ? QStringLiteral("maxTimeMs") : QString();
            if (!key.isEmpty()) {
                search.setModifierPassSetting(0, key, QStringLiteral("770"));
                v.history->reset();
                const auto changed = search.modifierPasses();
                v.feed("resetpass");
                v.approve();
                Check(Until([&] { return search.modifierPasses().value(0).toMap().value(QStringLiteral("settings")).toMap()
                                         .value(key).toString() != QLatin1String("770"); }, 3000), "spoken pass reset not applied");
                Check(v.history->undo() && search.modifierPasses() == changed, "spoken pass reset undo");
                search.setModifierPassSetting(0, key, passes.value(0).toMap().value(QStringLiteral("settings")).toMap().value(key).toString());
                v.history->reset();
            }
        }
        v.feed("firstinput");
        Check(Until([&] { return said().contains(QStringLiteral(" s · ")); }, 3000), "spoken first input");
        const auto atFirst = viewer.timeMs();
        v.feed("nextinput");
        Check(Until([&] { return viewer.timeMs() > atFirst; }, 3000), "spoken next input");
        v.feed("previnput");
        Check(Until([&] { return viewer.timeMs() == atFirst; }, 3000), "spoken previous input");
        v.feed("summary");
        Check(Until([&] { return said().contains(QStringLiteral("passes on")); }, 3000), "spoken setup summary");
        v.feed("describe");
        Check(Until([&] { return said().startsWith(QStringLiteral("Pass 1:")); }, 3000), "spoken pass description");
        v.feed("available");
        Check(Until([&] { return said().contains(QStringLiteral("show car state")); }, 3000), "spoken availability");

        v.feed("evaluate");
        v.approve();
        Check(Until([&] { return !search.evaluatingBase() && !search.baseEvaluationText().isEmpty(); }, 20000),
              "spoken base evaluation did not finish");
        v.feed("score");
        Check(Until([&] { return said().size() > 8 && search.baseEvaluationText().simplified().contains(said().left(24)); }, 3000),
              "spoken base score is not the app's evaluation");

        // A base with an input inside the spoken range (A12's has none there).
        search.setBaseInputScript(search.baseInputScript() + QStringLiteral("\n1.50 press left\n1.80 rel left"));
        const auto base = search.baseInputScript();
        v.history->reset();
        v.feed("between");
        if (v.bar->property("pendingReview").toBool()) {
            v.approve();
            Check(Until([&] { return search.baseInputScript() != base; }, 3000), "spoken range delete not applied");
            v.feed("undobase");
            v.approve();
            Check(Until([&] { return search.baseInputScript() == base; }, 3000), "spoken base undo not applied");
        } else {
            std::cout << "  (range crosses a held input on A12: refused, base kept)\n";
            Check(search.baseInputScript() == base, "refused range changed the base");
        }

        auto *const preview = v.fixture.tabs().attemptPreview();
        preview->setProperty("enabled", false);
        v.feed("preview");
        Check(Until([&] { return preview->property("enabled").toBool(); }, 9000), "spoken preview toggle");

        v.feed("drive");
        Check(Until([&] { return viewer.manualDriving(); }, 9000), "spoken drive start");
        v.feed("stopdrive");
        Check(Until([&] { return !viewer.manualDriving(); }, 9000), "spoken drive stop");
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// After a short one-worker Velocity search (test setup, not voiced): History
// listing, keep/copy the best, CPU-only devices, run choice, the attempt
// preview read and cancelling a base evaluation, all spoken.
void CheckRegistryVoice4(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        const auto said = [&] { return v.label->property("text").toString(); };
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        search.setEvaluationTargetId(QStringLiteral("velocity"));
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20000"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
        search.setSimulationHorizonMs(QStringLiteral("20000"));
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        search.setRandomizeSeedsOnStart(false);
        Check(search.canStart(), "invalid one-worker Velocity fixture");
        search.startLocalSearch(search.resolvedSearchDevices());
        Check(Until([&] { return search.running(); }, 5000), "fixture search did not start");
        Until([&] { return !search.bestInputsText().trimmed().isEmpty() &&
                           search.bestInputsText() != search.baseInputScript(); }, 12000);
        search.stopSearch();
        Check(Until([&] { return !search.running() && !search.stopping(); }, 10000), "fixture search did not stop");
        const auto best = search.bestInputsText();
        const auto base = search.baseInputScript();
        Check(!best.trimmed().isEmpty() && best != base, "no distinct best from the fixture search");

        v.feed("history");
        Check(Until([&] { return said().startsWith(QStringLiteral("History · ")); }, 3000), "spoken History listing");

        if (auto *const clipboard = QGuiApplication::clipboard()) {
            clipboard->clear();
            v.feed("copy");
            const bool copied = Until([&] { return clipboard->text() == best; }, 9000);
            if (!copied) std::cout << "  copy reply: '" << said().toStdString() << "' clipboard=" << clipboard->text().size() << '\n';
            Check(copied, "spoken copy did not put the best on the clipboard");
        }

        v.history->reset();
        v.feed("keep");
        v.approve();
        Check(Until([&] { return search.baseInputScript() == best; }, 3000), "spoken keep did not make the best the base");
        Check(v.history->undo() && search.baseInputScript() == base, "keep undo");

        search.setSearchDeviceIds(QString());
        if (search.searchDeviceIds() != QLatin1String("cpu")) {
            v.history->reset();
            v.feed("cpu");
            v.approve();
            Check(Until([&] { return search.searchDeviceIds() == QLatin1String("cpu"); }, 3000), "spoken CPU-only not applied");
        } else {
            std::cout << "  (devices already CPU only; cpu utterance skipped)\n";
        }

        const auto runs = viewer.runOptions();
        bool hasPreview = false;
        QString other;
        for (const auto &r : runs) {
            const auto id = r.toMap().value("id").toString();
            if (id == QLatin1String("preview")) hasPreview = true; else if (other.isEmpty()) other = id;
        }
        if (hasPreview && !other.isEmpty()) {
            viewer.setSelectedRunId(other);
            v.feed("run");
            Check(Until([&] { return viewer.selectedRunId() == QLatin1String("preview"); }, 9000), "spoken run choice");
        } else {
            std::cout << "  (runs: " << runs.size() << "; no second run to switch from)\n";
        }

        if (auto *const clipboard = QGuiApplication::clipboard()) {
            clipboard->clear();
            v.feed("runcode");
            Check(Until([&] { return clipboard->text().startsWith(QStringLiteral("FT")); }, 20000),
                  "spoken run code did not reach the clipboard");
        }

        auto *const preview = v.fixture.tabs().attemptPreview();
        preview->setProperty("enabled", true);
        Until([&] { return !preview->property("working").toBool() && preview->property("attempts").toInt() > 0; }, 15000);
        v.feed("attempts");
        Check(Until([&] { return !said().isEmpty(); }, 3000), "spoken attempt preview read");

        search.evaluateBase();
        if (search.evaluatingBase()) {
            v.feed("cancel");
            if (v.bar->property("pendingReview").toBool() && search.evaluatingBase()) {
                v.approve();
                Check(Until([&] { return !search.evaluatingBase(); }, 9000), "spoken cancel did not stop the evaluation");
            } else {
                std::cout << "  (evaluation finished before the spoken cancel)\n";
            }
        }
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// Base timing edit and the simulation debugger by speech.
void CheckRegistryVoice5(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        search.setBaseInputScript(search.baseInputScript() + QStringLiteral("\n19.50 press left\n19.60 rel left"));
        const auto base = search.baseInputScript();
        const auto before = forevertas::ParseInputScript(base.toStdString());
        v.history->reset();
        v.feed("shift");
        {
            v.approve();
            Check(Until([&] { return search.baseInputScript() != base; }, 3000), "spoken shift not applied");
            const auto after = forevertas::ParseInputScript(search.baseInputScript().toStdString());
            std::vector<std::int64_t> a, b;
            for (const auto &c : before.commands) a.push_back(c.userTimeMs > 2000 ? c.userTimeMs + 100 : c.userTimeMs);
            for (const auto &c : after.commands) b.push_back(c.userTimeMs);
            std::sort(a.begin(), a.end());
            std::sort(b.begin(), b.end());
            Check(after && a == b, "spoken shift did not move exactly the inputs after 2 s by 100 ms");
            Check(v.history->undo() && search.baseInputScript() == base, "shift undo");
        }
        auto &tabs = v.fixture.tabs();
        const int count = tabs.count();
        v.feed("newtab");
        Check(Until([&] { return tabs.count() == count + 1; }, 9000), "spoken new tab");
        v.feed("closetab");
        v.approve();
        Check(Until([&] { return tabs.count() == count; }, 3000), "spoken close tab");
        v.feed("duplicate");
        Check(Until([&] { return tabs.count() == count + 1; }, 9000), "spoken duplicate tab");
        v.feed("closetab");
        v.approve();
        Check(Until([&] { return tabs.count() == count; }, 3000), "spoken close of the duplicate");
        if (auto *const clipboard = QGuiApplication::clipboard()) {
            clipboard->clear();
            v.feed("settingscode");
            Check(Until([&] { return !clipboard->text().isEmpty(); }, 9000), "spoken settings code");
        }

        v.feed("readinputs");
        Check(Until([&] { return v.label->property("text").toString().contains(QStringLiteral("5.00–6.00 s")); }, 3000),
              "spoken input range read");
        viewer.setTimeMs(3000);
        v.feed("debug");
        // The debugger needs its native worker and tools; where it is not
        // available the spoken start must be a clean refusal.
        if (!viewer.simulationDebugger()->available()) {
            Until([&] { return !v.label->property("text").toString().isEmpty(); }, 3000);
            std::cout << "  (debugger unavailable here; spoken start refused: "
                      << v.label->property("text").toString().toStdString() << ")\n";
            Check(!viewer.simulationDebugger()->active(), "unavailable debugger reported active");
        } else {
            Check(Until([&] { return viewer.simulationDebugger()->active(); }, 9000), "spoken debugger start");
            v.feed("undebug");
            Check(Until([&] { return !viewer.simulationDebugger()->active(); }, 9000), "spoken debugger close");
        }
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// Conditions, seeds, simulation backend and the comparison car by speech.
void CheckRegistryVoice6(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        const auto said = [&] { return v.label->property("text").toString(); };
        search.setConditionScript(QStringLiteral("y > 10"));
        v.history->reset();
        v.feed("condition");
        Check(Until([&] { return said().contains(QStringLiteral("y > 10")); }, 3000), "spoken condition read");
        v.feed("clearcondition");
        v.approve();
        Check(Until([&] { return search.conditionScript().isEmpty(); }, 3000), "spoken condition clear");
        Check(v.history->undo() && search.conditionScript() == QLatin1String("y > 10"), "condition undo");
        search.setRandomizeSeedsOnStart(true);
        v.history->reset();
        v.feed("seeds");
        v.approve();
        Check(Until([&] { return !search.randomizeSeedsOnStart(); }, 3000), "spoken fixed seeds");
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        v.history->reset();
        v.feed("backend");
        v.approve();
        Check(Until([&] { return search.simulationBackendId() == QLatin1String("reference"); }, 3000), "spoken backend");
        Check(v.history->undo() && search.simulationBackendId() == QLatin1String("optimized-cpu"), "backend undo");
        viewer.loadComparison(search.replayPath());
        Check(Until([&] { return !viewer.comparisonLoading() && !viewer.comparisonName().isEmpty(); }, 20000),
              "comparison car fixture did not load");
        v.feed("removecomparison");
        Check(Until([&] { return viewer.comparisonName().isEmpty(); }, 9000), "spoken comparison removal");
        const auto passes = search.modifierPasses();
        v.history->reset();
        v.feed("passrange");
        v.approve();
        Check(Until([&] { return !search.modifierPasses().value(0).toMap().value("enabled", true).toBool() &&
                                 !search.modifierPasses().value(1).toMap().value("enabled", true).toBool(); }, 3000),
              "spoken pass range");
        Check(v.history->undo() && search.modifierPasses() == passes, "pass range undo");
        v.feed("attempts");
        v.approve();
        Check(Until([&] { return search.autoRestartAttemptsEnabled() && search.autoRestartAttempts() == "1000"; }, 3000),
              "spoken attempts limit");
        v.feed("stall");
        v.approve();
        Check(Until([&] { return search.autoRestartStallEnabled() && search.autoRestartStall() == "00:02:00"; }, 3000),
              "spoken stall limit");
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// One ordinary session by voice, mixing earlier and new commands:
// strategy, pass, reviewed start, progress, current best, reviewed stop,
// keep the best, History, undo the base.
void CheckVoiceJourney(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        const auto said = [&] { return v.label->property("text").toString(); };
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        search.setEvaluationTargetId(QStringLiteral("velocity"));
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20000"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
        search.setSimulationHorizonMs(QStringLiteral("20000"));
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        search.setRandomizeSeedsOnStart(false);
        search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kTreeSearchId));
        const auto base = search.baseInputScript();
        v.feed("strategy");
        v.approve();
        Check(Until([&] { return search.searchAlgorithmId() == QLatin1String(forevertas::kBasicBruteForceSearchId); }, 3000),
              "journey: strategy");
        v.feed("pass");
        v.approve();
        Check(Until([&] { return !search.modifierPasses().value(1).toMap().value("enabled", true).toBool(); }, 3000),
              "journey: pass");
        Check(search.canStart(), "journey: setup cannot start");
        v.feed("start");
        v.approve();
        Check(Until([&] { return search.running(); }, 5000), "journey: start");
        Until([&] { return search.iterationCountRawText().toULongLong() > 0; }, 8000);
        v.feed("attempts");
        Check(Until([&] { return !said().isEmpty(); }, 3000), "journey: progress read");
        Until([&] { return !search.bestInputsText().trimmed().isEmpty() && search.bestInputsText() != base; }, 8000);
        v.feed("best");
        v.feed("stop");
        v.approve();
        Check(Until([&] { return !search.running() && !search.stopping(); }, 10000), "journey: stop");
        const auto best = search.bestInputsText();
        Check(!best.trimmed().isEmpty() && best != base, "journey: no distinct best");
        v.feed("keep");
        v.approve();
        Check(Until([&] { return search.baseInputScript() == best; }, 3000), "journey: keep");
        v.feed("history");
        Check(Until([&] { return said().startsWith(QStringLiteral("History · ")); }, 3000), "journey: History");
        v.feed("undobase");
        v.approve();
        Check(Until([&] { return search.baseInputScript() == base; }, 3000), "journey: undo base");
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// TAS and tab management by speech: branch here, rename, setup to TAS, new from start.
void CheckRegistryVoice7(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &tabs = v.fixture.tabs();
        auto &viewer = v.fixture.viewer();
        const int count = tabs.count();
        const auto source = tabs.current()->tas()->id();
        viewer.setTimeMs(6000);
        v.feed("branch");
        v.approve();
        Check(Until([&] { return tabs.count() == count + 1 && tabs.current()->tas()->id() != source; }, 5000), "spoken branch");
        Check(Until([&] { return !tabs.current()->viewer()->loading(); }, 25000), "branched tab did not load");
        v.feed("rename");
        v.approve();
        Check(Until([&] { return tabs.current()->name() == QLatin1String("speed test"); }, 3000), "spoken rename");
        v.feed("renametas");
        v.approve();
        Check(Until([&] { return tabs.current()->tas()->name() == QLatin1String("speed test"); }, 3000), "spoken TAS rename");
        v.feed("savesetup");
        v.approve();
        v.feed("fromstart");
        v.approve();
        Check(Until([&] { return tabs.count() == count + 2; }, 5000), "spoken new TAS from start");
        v.feed("listtas");
        Check(Until([&] { return v.label->property("text").toString().contains(QStringLiteral("TAS on this map")); }, 3000),
              "spoken TAS list");
        const auto first = tabs.library().tasesForMap(tabs.current()->tas()->mapKey()).value(0);
        v.feed("opentas");
        if (first == tabs.current()->tas()) {
            std::cout << "  (TAS 1 is this tab's)\n";
        } else {
            v.approve();
            Check(Until([&] { return tabs.current()->tas() == first; }, 5000), "spoken TAS open");
        }
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// Actions on an explicitly selected, completed History row, by speech. The
// rows come from a finite native search saved like the app saves one
// (as in CheckA12HistoryCopy), then the row is chosen in the real panel.
void CheckRegistryVoice8(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        using namespace forevertas;
        auto &source = v.fixture.controller();
        auto *const sourceTab = v.fixture.tabs().current();
        auto *const sourceTas = sourceTab->tas();
        SearchRequest request{packs.toStdString(), source.replayPath().toStdString()};
        request.backend = PhysicsBackend::OptimizedCpu;
        request.validationSeed = source.validationSeed();
        request.simulationHorizonMs = 20000;
        const auto donor = ParseInputScript("0.00 press up\n0.50 press left\n0.90 rel left\n");
        request.baseInputCommands = donor.commands;
        request.modifiers.front().settings["minTimeMs"] = "500";
        request.modifiers.front().settings["maxTimeMs"] = "6380";
        auto target = FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings;
        target["minTimeMs"] = "0";
        target["maxTimeMs"] = "20000";
        target["mode"] = "total";
        request.evaluationTarget = {kVelocityEvaluationId, target};
        SearchRunControl bound;
        bound.iterationLimit = 12;
        bound.sampleBestTimeline = false;
        const auto result = RunSearch(request, &bound);
        Check(result.iterations == 12 && !result.bestInputs.empty(), "no completed native result for the History fixture");
        SearchTags tags;
        tags.tasId = sourceTas->id(); tags.tasName = sourceTas->name(); tags.tabId = sourceTab->id();
        tags.tabName = sourceTab->name(); tags.searchId = 1; tags.mapKey = sourceTas->mapKey(); tags.mapName = sourceTas->mapName();
        tags.setup = SetupLibrary::SearchSetup(source);  // as SearchController saves it
        const auto session = SearchSessionStore::Create(request, tags);
        SearchSessionStore::SaveCycle(session, request, 1, result, sourceTas->baseRevision());
        const auto saved = SearchSessionStore::Cycle(session.directory, 1);
        const auto expected = SearchSessionStore::Inputs(session.directory, saved.value("inputFile").toString());
        auto *panel = FindVisual(v.window->contentItem(), "historyPanel");
        auto *dock = FindVisual(v.window->contentItem(), "dockSpace");
        auto *history = v.fixture.tabs().history();
        Check(panel && dock && history && QMetaObject::invokeMethod(dock, "setOpen",
              Q_ARG(QVariant, QVariant("history")), Q_ARG(QVariant, QVariant(true))), "cannot reveal History");
        Check(Until([&] {
            QVariant shown;
            return QMetaObject::invokeMethod(dock, "selectShownPanel", Q_RETURN_ARG(QVariant, shown),
                                             Q_ARG(QVariant, QVariant("history"))) && shown.toBool() && panel->isVisible();
        }), "History dock not visible");
        OpenHistoryGroup(history, panel, session.directory);
        Check(Until([&] { return history->indexOf(session.directory, 1) >= 0; }), "History did not list the saved row");
        Check(history->indexOf(session.directory, 1) == 0, "the saved row is not History row 1");
        // The row is chosen by voice too, as a click would choose it.
        v.feed("selectrow");
        Check(Until([&] { return panel->property("voiceResultKey").toString() == history->get(0).value("key").toString(); }, 9000),
              "spoken History row selection");

        const auto base = source.baseInputScript();
        v.history->reset();
        v.feed("keepselected");
        v.approve();
        Check(Until([&] { return source.baseInputScript() == expected; }, 3000), "spoken History keep");
        Check(v.history->undo() && source.baseInputScript() == base, "History keep undo");
        v.feed("selectrow");
        Check(Until([&] { return panel->property("voiceResultKey").toString() == history->get(0).value("key").toString(); }, 9000),
              "spoken History row selection again");
        if (auto *const clipboard = QGuiApplication::clipboard()) {
            clipboard->clear();
            v.feed("copyinputs");
            const bool copied = Until([&] { return clipboard->text() == expected; }, 9000);
            Check(copied, "spoken History input copy");
            clipboard->clear();
            v.feed("sharerun");
            Check(Until([&] { return clipboard->text().startsWith(QStringLiteral("FT")); }, 20000), "spoken History run code");
        }
        const auto strategy = source.searchAlgorithmId();
        source.setSearchAlgorithmId(QString::fromLatin1(kTreeSearchId));
        v.history->reset();
        v.feed("usesetup");
        v.approve();
        Check(Until([&] { return source.searchAlgorithmId() != QLatin1String(kTreeSearchId); }, 3000), "spoken History setup");
        Q_UNUSED(strategy);
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// Panels and layout by speech, checked on the real dock.
void CheckRegistryVoice9(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto *dock = FindVisual(v.window->contentItem(), "dockSpace");
        Check(dock != nullptr, "no dock");
        const auto showing = [&](const char *panel) {
            QVariant shown;
            QMetaObject::invokeMethod(dock, "showingPanel", Q_RETURN_ARG(QVariant, shown), Q_ARG(QVariant, QVariant(panel)));
            return shown.toBool();
        };
        QMetaObject::invokeMethod(dock, "setOpen", Q_ARG(QVariant, QVariant("history")), Q_ARG(QVariant, QVariant(false)));
        Check(!showing("history"), "History already shown");
        v.feed("showhistory");
        Check(Until([&] { return showing("history"); }, 9000), "spoken show History panel");
        v.feed("showtelemetry");
        Check(Until([&] { return showing("telemetry"); }, 9000), "spoken show telemetry panel");
        v.feed("closehistory");
        Check(Until([&] {
            QVariant open;
            QMetaObject::invokeMethod(dock, "isOpen", Q_RETURN_ARG(QVariant, open), Q_ARG(QVariant, QVariant("history")));
            return !open.toBool();
        }, 9000), "spoken close History panel");
        v.feed("hideall");
        Check(Until([&] { return dock->property("hideAll").toBool(); }, 9000), "spoken hide all panels");
        v.feed("showall");
        Check(Until([&] { return !dock->property("hideAll").toBool(); }, 9000), "spoken show all panels");
        v.feed("video");
        auto *exportDialog = v.window->findChild<QObject *>(QStringLiteral("videoExportDialog"));
        Check(Until([&] {
            const auto said = v.label->property("text").toString();
            return (exportDialog && exportDialog->property("visible").toBool()) || said.contains(QStringLiteral("isn't available"));
        }, 9000), "spoken video export neither opened nor was refused");
        std::cout << "  video export: " << (exportDialog && exportDialog->property("visible").toBool() ? "dialog open" : "not available here") << '\n';
        if (exportDialog) QMetaObject::invokeMethod(exportDialog, "close");
        auto *palette = v.window->findChild<QObject *>(QStringLiteral("localCommandPalette"));
        v.feed("still");
        const auto cue = [&] { return palette ? palette->property("cueMode").toInt() : -1; };
        Check(palette && Until([&] { return cue() == 1; }, 9000), "spoken still highlights");
        v.feed("guided");
        Check(Until([&] { return cue() == 0; }, 9000), "spoken guided cursor");
        v.feed("reset");
        v.approve();
        Check(Until([&] { return v.label->property("text").toString().contains(QStringLiteral("reset")); }, 3000),
              "spoken layout reset not reported");
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// In-place input edits by speech: change an analog value, undo it by voice, delete the inputs at a time.
// Rewinding a manual drive by speech (its own case: driving renders every frame).
void CheckRegistryVoice12(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        const auto base = search.baseInputScript();
        const auto said = [&] { return v.label->property("text").toString(); };
        viewer.loadComparison(search.replayPath());
        Check(Until([&] { return !viewer.comparisonLoading() && !viewer.comparisonName().isEmpty(); }, 20000),
              "A12 Comparison fixture did not load");
        v.feed("layout");
        Check(said().contains(QStringLiteral("pickups")) && said().contains(QStringLiteral(" m")),
              "spoken map layout did not return sampled path length and pickup count");
        v.feed("splits");
        Check((said().startsWith(QStringLiteral("Finish:")) || said().startsWith(QStringLiteral("Pickup "))) &&
              search.baseInputScript() == base, "spoken split comparison failed or changed the base");
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        search.setEvaluationTargetId(QStringLiteral("velocity"));
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20000"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
        search.setSimulationHorizonMs(QStringLiteral("20000"));
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        search.setRandomizeSeedsOnStart(false);
        search.setSearchAlgorithmId(QString::fromLatin1(forevertas::kBasicBruteForceSearchId));
        Check(search.canStart(), "existing-job proof needs a runnable search");
        search.startLocalSearch(search.resolvedSearchDevices());
        Check(Until([&] { return search.running() && search.attemptCount() > 0; }, 12000),
              "optimized CPU search did not yield an attempt");
        const auto job = search.searchSerial();
        v.feed("notify");
        Check(!search.localAttemptAlert(), "armed a one-shot before review");
        v.approve();
        Check(search.localAttemptAlert() == 5000 && search.searchSerial() == job, "wrong attempt threshold or job");
        v.feed("cancel");
        Check(search.localAttemptAlert() == 5000, "cancelled an alert before review");
        v.approve();
        Check(!search.localAttemptAlert() && search.searchSerial() == job && search.running(),
              "spoken cancellation also stopped the search");
        Check(Until([&] { return !search.bestInputsText().trimmed().isEmpty(); }, 10000), "no best inputs");
        search.stopSearch();
        Check(Until([&] { return !search.running() && !search.stopping(); }, 10000), "search did not settle");
        const auto best = search.bestInputsText().toUtf8();
        auto *history = v.fixture.tabs().history();
        auto *dock = FindVisual(v.window->contentItem(), "dockSpace");
        auto *panel = FindVisual(v.window->contentItem(), "historyPanel");
        Check(panel && history && dock && QMetaObject::invokeMethod(dock, "setOpen",
              Q_ARG(QVariant, QVariant("history")), Q_ARG(QVariant, QVariant(true))), "cannot reveal History");
        Check(Until([&] {
            QVariant shown;
            return QMetaObject::invokeMethod(dock, "selectShownPanel", Q_RETURN_ARG(QVariant, shown),
                   Q_ARG(QVariant, QVariant("history"))) && shown.toBool() && panel->isVisible();
        }), "History panel is hidden");
        history->reload();
        Check(Until([&] { return !history->loading() && history->searches()->count() > 0; }), "search not listed");
        const auto key = history->searches()->get(0).value("key").toString();
        v.feed("open");
        Check(Until([&] { return history->search() == key && !history->readingRows() && history->count() > 0; }, 10000),
              "spoken search group did not open its own rows");

        QTemporaryDir chosen;
        Check(chosen.isValid(), "no temporary directory for voice export");
        const auto temporaryRoot = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
        qunsetenv("FOREVERTAS_AUTORESTARTS_ROOT");
        const auto restoreRoot = qScopeGuard([&] {
            qputenv("FOREVERTAS_AUTORESTARTS_ROOT", temporaryRoot);
        });
        AppPreferences::Instance().setResultsFolder(chosen.path());
        QFile saved(chosen.filePath(QStringLiteral("forevertas-best-finish-run.txt")));
        v.feed("export");
        Check(!saved.exists(), "an export was written before review");
        v.approve();
        Check(saved.open(QIODevice::ReadOnly) && saved.readAll() == best, "spoken export mismatch");
        saved.close();
        v.feed("undo");
        Check(v.bar->property("pendingReview").toBool() && said().contains(QStringLiteral("Trash")),
              "Undo does not identify a reviewed move to Trash");
        // This is a real test, so don't send anything to the user's Trash.
        QTest::keyClick(v.window, Qt::Key_Escape);
        Check(Until([&] { return !v.bar->property("pendingReview").toBool(); }) && saved.exists() &&
              search.baseInputScript() == base, "cancelled Undo touched the file or the TAS");
        AppPreferences::Instance().setResultsFolder({});
    });
}

void CheckRegistryVoice11(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &viewer = v.fixture.viewer();
        const auto said = [&] { return v.label->property("text").toString(); };
        viewer.pause();
        viewer.setTimeMs(3000);
        v.feed("drive");
        Check(Until([&] { return viewer.manualDriving(); }, 9000), "spoken drive start");
        const qint64 before = viewer.timeMs();
        v.feed("rewind");
        Check(Until([&] { return said().startsWith(QStringLiteral("Back")); }, 9000), "spoken rewind while driving");
        Check(viewer.manualDriving(), "the drive ended on a rewind");
        Check(viewer.timeMs() < before + 1000, "the race did not go back");
        v.feed("stopdrive");
        Check(Until([&] { return !viewer.manualDriving(); }, 9000), "spoken drive stop after a rewind");
    });
}

void CheckRegistryVoice10(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        const auto script = QStringLiteral("0.00 press up\n1.20 steer 30000\n1.20 press left\n1.50 steer 0\n");
        search.setBaseInputScript(script);
        v.history->reset();
        v.feed("change");
        v.approve();
        Check(Until([&] { return search.baseInputScript().contains(QStringLiteral("\n1.20 steer 20000\n")); }, 3000),
              "spoken analog change");
        v.feed("undo");
        Check(Until([&] { return search.baseInputScript() == script; }, 3000), "spoken undo of the change");
        v.feed("deleteat");
        v.approve();
        Check(Until([&] { return search.baseInputScript() == QStringLiteral("0.00 press up\n1.50 steer 0\n"); }, 3000),
              "spoken delete at a time");
        auto &display = DurationDisplay::Instance();
        display.setUnit(QStringLiteral("ms"));
        v.feed("seconds");
        Check(Until([&] { return display.unit() == QLatin1String("seconds"); }, 3000), "spoken time unit");
        auto &preferences = AppPreferences::Instance();
        preferences.setCheckpointNumbers(false);
        v.feed("numbers");
        Check(Until([&] { return preferences.checkpointNumbers(); }, 3000), "spoken checkpoint numbers");
        preferences.setEcoMode(false);
        v.feed("eco");
        Check(Until([&] { return preferences.ecoMode(); }, 3000), "spoken eco mode");
        preferences.setEcoMode(false);
        auto *const board = v.fixture.viewer().whiteboard();
        v.feed("draw");
        Check(Until([&] { return board->active(); }, 3000), "spoken start drawing");
        v.feed("nodraw");
        Check(Until([&] { return !board->active(); }, 3000), "spoken stop drawing");
        v.feed("hidedrawings");
        Check(Until([&] { return v.label->property("text").toString().contains(QStringLiteral("drawing")); }, 3000),
              "spoken hide drawings");
        auto &viewer = v.fixture.viewer();
        const auto run = viewer.selectedRunId();
        if (viewer.hasTrajectoryForRun(run)) {
            viewer.setTrajectoryVisibleForRun(run, true);
            v.feed("hidetrajectory");
            Check(Until([&] { return !viewer.trajectoryVisibleForRun(run); }, 3000), "spoken hide trajectory");
            v.feed("showtrajectory");
            Check(Until([&] { return viewer.trajectoryVisibleForRun(run); }, 3000), "spoken show trajectory");
        } else {
            std::cout << "  (the shown run has no trajectory)\n";
        }
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
// An editing loop by voice only: seek, read the car, add an input (reviewed),
// read the inputs around it, evaluate, read the score, undo the base change.
void CheckVoiceJourney2(const QString &packs, const QString &model, const QString &samples) {
    WithA12Voice(packs, model, samples, [&](RegistryVoice &v) {
        auto &search = v.fixture.controller();
        auto &viewer = v.fixture.viewer();
        const auto said = [&] { return v.label->property("text").toString(); };
        const auto base = search.baseInputScript();
        viewer.setTimeMs(0);
        v.feed("seek");
        Check(Until([&] { return viewer.timeMs() == 6380; }, 9000), "journey 2: checkpoint seek");
        v.feed("car");
        Check(Until([&] { return said().contains(QStringLiteral("km/h")); }, 3000), "journey 2: car state");
        v.feed("press");
        v.approve();
        Check(Until([&] { return search.baseInputScript().contains(QStringLiteral("15.00 press left")); }, 3000),
              "journey 2: spoken input added");
        v.feed("read");
        Check(Until([&] {
            return v.bar->property("outcome").toMap().value("data").toMap().value("lines").toStringList()
                    .contains(QStringLiteral("15.00 press left"));
        }, 3000), "journey 2: inputs read back");
        v.feed("evaluate");
        v.approve();
        Check(Until([&] { return !search.evaluatingBase() && !search.baseEvaluationText().isEmpty(); }, 20000), "journey 2: evaluation");
        v.feed("score");
        Check(Until([&] { return said().contains(QStringLiteral(":")); }, 3000), "journey 2: score");
        v.feed("undobase");
        v.approve();
        Check(Until([&] { return search.baseInputScript() == base; }, 3000), "journey 2: base restored");
    });
}
#endif

void CheckReplay(const QString &packs, const QString &replay, bool benchmark) {
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    LocalControl local(fixture.tabs());
    search.setReplayPath(replay);
    search.setSearchDeviceIds(QStringLiteral("cpu"));
    search.setRandomizeSeedsOnStart(false);
    search.setSimulationHorizonMs(QStringLiteral("1000"));
    search.setPreviewExtentMs(QStringLiteral("1000"));
    search.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("990"));
    search.setEvaluationTargetId(QStringLiteral("velocity"));
    search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
    search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
    Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() > 25 &&
                             !search.tas()->mapKey().isEmpty(); }), "map did not load");
    Check(Status(Send(local, QStringLiteral("go to 0.20"))) == QStringLiteral("ok") &&
          viewer.timeMs() == 200 && viewer.currentTick() == 20 && !viewer.playing(), "seek to clock");
    Check(Status(Send(local, QStringLiteral("step back three ticks"))) == QStringLiteral("ok") &&
          viewer.timeMs() == 170 && viewer.currentTick() == 17, "tick step");
    Check(Status(Send(local, QStringLiteral("play"))) == QStringLiteral("ok") && viewer.playing(), "play");
    Check(Status(Send(local, QStringLiteral("go to tick 12"))) == QStringLiteral("ok") &&
          viewer.timeMs() == 120 && !viewer.playing(), "seek while playing");
    QTest::qWait(50);
    Check(viewer.timeMs() == 120 && !viewer.playing(), "playback overrode a seek");
    // A request whose changing command is refused does nothing at all: the
    // seek in it does not run either.
    {
        const auto compound = Status(Send(local, QStringLiteral("seek 0.10 then stop search")));
        Check((compound == QStringLiteral("invalid") || compound == QStringLiteral("blocked")) &&
              viewer.timeMs() == 120, "compound seek accepted");
    }
    Check(Status(Send(local, QStringLiteral("where am I"))) == QStringLiteral("ok"), "clock query");
    Check(Status(Send(local, QStringLiteral("resume"))) == QStringLiteral("ok") &&
          Status(Send(local, QStringLiteral("pause"))) == QStringLiteral("ok") && !viewer.playing(),
          "pause running playback");
    if (benchmark) {
        Measure("loaded viewer: begin + seek + clock reply", 3000, [&](int i) {
            const auto response = Send(local, i % 2 ? QStringLiteral("go to 0.10") : QStringLiteral("go to 0.20"));
            if (Status(response) != QLatin1String("ok") || viewer.timeMs() != (i % 2 ? 100 : 200))
                throw std::runtime_error("viewer benchmark failed");
        });
    }
    if (!search.canStart()) std::cerr << "invalid setup: " << search.validationMessage().toStdString() << '\n';
    Check(search.canStart() && search.resolvedSearchDevices() == QStringList{QStringLiteral("cpu")},
          "not a valid single-CPU setup");
    search.startLocalSearch({});
    search.startLocalSearch({QStringLiteral("remote")});
    search.startLocalSearch({QStringLiteral("cuda")});
    Check(!search.running() && search.searchSerial() == 0, "accepted an empty, remote or different allocation");
    const auto start = Send(local, QStringLiteral("start search"));
    Check(Status(start) == QStringLiteral("review") && !search.running(), "start skipped review");
    const auto started = local.confirm(Ticket(start));
    Check(Status(started) == QStringLiteral("accepted") && search.running() &&
          search.runningDeviceIds() == QStringList{QStringLiteral("cpu")}, "local CPU start failed");
    Check(Status(local.confirm(Ticket(start))) == QStringLiteral("stale") &&
          Status(Send(local, QStringLiteral("horizon 2s"))) == QStringLiteral("blocked"),
          "retried start or edit succeeded while busy");
    Check(Until([&] { return search.iterationCountRawText().toULongLong() > 0 || !search.running(); }, 15000)
          && search.running(), "no CPU search iterations");
    const auto progress = Send(local, QStringLiteral("how many attempts"));
    Check(progress.value(QStringLiteral("data")).toMap().value(QStringLiteral("attempts")).toULongLong() > 0,
          "progress did not reflect the live search");
    const auto stop = Send(local, QStringLiteral("stop search"));
    Check(Status(stop) == QStringLiteral("review") && !search.stopping(), "stop skipped review");
    Check(Status(local.confirm(Ticket(stop))) == QStringLiteral("accepted") &&
          Until([&] { return !search.running(); }), "local stop failed");
    Check(Status(local.confirm(Ticket(stop))) == QStringLiteral("stale"), "duplicate stop");
    // A user restarts via the ordinary app while a local command is waiting.
    // The old ticket cannot change the running setup, and an in-flight stop
    // card cannot stop a later job.
    const auto horizonBefore = search.simulationHorizonMs();
    const auto held = Send(local, QStringLiteral("horizon 12s"));
    Check(Status(held) == "review", "missing pre-restart review");
    search.startLocalSearch({QStringLiteral("cpu")});
    Check(search.running() && Status(local.confirm(Ticket(held))) == "stale" &&
          search.simulationHorizonMs() == horizonBefore, "restart did not retire the previous setup ticket");
    const auto previousJob = search.searchSerial();
    const auto heldStop = Send(local, QStringLiteral("stop search"));
    Check(Status(heldStop) == "review", "missing old job stop card");
    search.stopSearch();
    Check(Until([&]{return !search.running();}), "normal stop did not drain before restart");
    search.startLocalSearch({QStringLiteral("cpu")});
    Check(search.running() && search.searchSerial() != previousJob &&
          Status(local.confirm(Ticket(heldStop))) == "stale" && !search.stopping(), "old stop card affected a different job");
    search.stopSearch();
    Check(Until([&]{return !search.running();}), "replacement job did not stop");

    // Install a short synthetic trajectory by the real loaded viewer API.
    // The test intentionally contains two pickups, unlike the A12 guide.
    // No search or map/settings/input mutation is involved in this stage.
    const auto revision = search.setup()->revision();
    const auto savedInputs = search.baseInputScript();
    std::vector<forevertas::SearchTimelineFrame> frames(11);
    for (std::size_t n = 0; n < frames.size(); ++n) {
        frames[n].timeMs = static_cast<std::int64_t>(n) * 10;
        frames[n].checkpointsTotal = 2;
        frames[n].checkpointsCollected = n >= 8 ? 2 : n >= 3 ? 1 : 0;
    }
    viewer.addSearchRun(packs, replay, frames);
    viewer.setCurrentTick(1);
    const auto ambiguous = Send(local, QStringLiteral("go at checkpoint time"));
    Check(Status(ambiguous) == "clarify" && viewer.timeMs() == 10 &&
          ambiguous.value("data").toMap().value("choices").toList().size() == 2,
          "an ambiguous pickup must make a real bounded clarification, not seek");
    QJsonObject choiceContext;
    forevertas::app::SetVoiceRequestObserver([&](const QJsonObject &request, const QJsonObject &) { choiceContext = request.value("context").toObject(); });
    const auto chosen = local.stageSpeech(local.begin(), QStringLiteral("second one"), 1.0);
    forevertas::app::SetVoiceRequestObserver({});
    Check(choiceContext.value("pending_choice").toBool(), "an answer to an open choice did not say a choice is pending");
    Check(Status(chosen) == "prepared" && viewer.timeMs() == 10 &&
          chosen.value("data").toMap().value("time_ms") == 80,
          "spoken selection failed to pin one offered real target");
    viewer.setCurrentTick(4);
    Check(Status(local.finishGuided(Ticket(chosen))) == "ok" && viewer.timeMs() == 80,
          "native seek changed the pinned choice while the playhead advanced");
    Check(Status(Send(local, QStringLiteral("go to the finish line"))) == "blocked" && viewer.timeMs() == 80,
          "an unfinished synthetic run was treated as if it finished");
    const auto newQuestion = Send(local, QStringLiteral("go at checkpoint time"));
    Check(Status(newQuestion) == "clarify", "a completed choice leaked into the next request");
    local.cancel();
    Check(Status(Send(local, QStringLiteral("first one"))) == "blocked" && viewer.timeMs() == 80,
          "a canceled choice remained usable");
    const auto scopeQuestion = Send(local, QStringLiteral("go at checkpoint time"));
    Check(Status(scopeQuestion) == "clarify", "new scope did not start a fresh query");
    frames[3].checkpointsCollected = 0;
    viewer.addSearchRun(packs, replay, frames);
    viewer.setCurrentTick(1);
    const auto stale = Send(local, QStringLiteral("first one"));
    Check((Status(stale) == "stale" || Status(stale) == "blocked") && viewer.timeMs() == 10 &&
          search.setup()->revision() == revision && search.baseInputScript() == savedInputs && !search.running(),
          "a replaced run must revoke its choices without an edit");
    // A standalone window pins the real selected-run, request-begin clock.
    // It must neither navigate the playhead nor create a search job.
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    history.reset();
    const auto originalPasses = search.modifierPasses();
    const auto originalTarget = search.evaluationTargetSettings();
    const auto originalAlgorithm = search.searchAlgorithmSettings();
    const auto originalKeys = search.setup()->values();
    const auto originalSerial = search.searchSerial();
    QSignalSpy writes(&search, &SearchController::modifierPassesChanged);
    Check(Status(Send(local, "set pass windows from the start until checkpoint time")) == "clarify" &&
          search.setup()->values() == originalKeys && writes.isEmpty(), "bare ambiguous window wrote a pass");
    const auto window = QStringLiteral("set pass windows from 20ms until the next checkpoint");
    viewer.setCurrentTick(1);
    const auto startedAt10 = local.begin();
    viewer.setCurrentTick(4);
    const auto draft = local.stageSpeech(startedAt10, window, .99);
    const auto row = draft.value("data").toMap().value("passes").toList().value(0).toMap();
    Check(Status(draft) == "prepared" && draft.value("data").toMap().value("checkpoint_ms") == 40 &&
          writes.isEmpty() && viewer.timeMs() == 40, "guided window failed to prepare against the pinned origin");
    // Run replacement above moved first pickup from 30 to 40; advancing past
    // its frame must not swap the fully fixed target to the second pickup.
    viewer.setCurrentTick(6);
    Check(Status(local.finishGuided(Ticket(draft))) == "stale" && writes.isEmpty(), "unvisited window was saved");
    viewer.setCurrentTick(1);
    const auto prepared = local.stageSpeech(local.begin(), window, 1);
    viewer.setCurrentTick(6);
    Check(Status(local.visitGuidedPass(Ticket(prepared), row.value("number").toInt(), row.value("id").toString())) == "staged",
          "wrong native row or detached guidance without concurrent writes");
    Check(writes.isEmpty() && viewer.timeMs() == 60 &&
          Status(local.finishGuided(Ticket(prepared))) == "ok" && writes.size() == 1 &&
          search.modifierPasses().first().toMap().value("settings").toMap().value("maxTimeMs") == "40",
          "atomic native window did not bind the intended pickup at the starting playhead");
    Check(search.evaluationTargetSettings() == originalTarget && search.searchAlgorithmSettings() == originalAlgorithm &&
          search.searchSerial() == originalSerial && !search.running() && search.baseInputScript() == savedInputs &&
          viewer.timeMs() == 60 && history.canUndo() && local.canUndoPassEdit(), "window edited another scope or started a job");
    Check(Status(Send(local, "undo last pass edit")) == "ok" && search.modifierPasses() == originalPasses &&
          search.setup()->values() == originalKeys && !history.canUndo(), "window needed more than one Undo");
    {
        // "passes from 30 ms": the module's open end is the finish. This run does not reach it, so the window ends
        // where the run (or the search) ends and the reply says so, instead of "That event is not available".
        LocalPassWindowPlan openEnd;
        openEnd.startMs = 30;
        openEnd.endEvent = ReplayEventReference{ReplayEventKind::Finish, 0, 0};
        LocalIntent openIntent{LocalAction::PassWindow, {}};
        openIntent.passWindow = std::make_shared<const LocalPassWindowPlan>(openEnd);
        const auto phrase = QStringLiteral("passes from 30 ms");
        SetVoiceUnderstanding([=](const QJsonObject &req) {
            if (req.value("transcript").toString() != phrase) return AnswerLocalVoiceRequest(req);
            return QJsonObject{{"interface", 1}, {"id", req.value("id")}, {"context_revision", req.value("context_revision")},
                               {"kind", "program"},
                               {"steps", QJsonArray{QJsonObject{{"capability", VoiceCapabilityName(LocalAction::PassWindow)},
                                                                {"args", EncodeLocalIntent(openIntent)}}}}};
        });
        // The search goes on after this 100 ms run stops (a run in progress): the window ends at the search end.
        const auto horizonBefore = search.simulationHorizonMs();
        search.setSimulationHorizonMs(QStringLiteral("200"));
        const auto passesBefore = search.modifierPasses();
        const auto endsAt = [&](const char *ms) {
            const auto rows = search.modifierPasses();
            if (rows.isEmpty()) return false;
            for (const auto &row : rows) {
                const auto settings = row.toMap().value("settings").toMap();
                if (row.toMap().value("enabled", true).toBool() &&
                    (settings.value("minTimeMs") != "30" || settings.value("maxTimeMs") != ms)) return false;
            }
            return true;
        };
        auto applied = Send(local, phrase);
        if (Status(applied) == "review") applied = local.confirm(Ticket(applied));
        if (Status(applied) != "ok") std::cerr << applied.value("message").toString().toStdString() << "\n";
        const QString note = "to the end of the search (0.2 s): this run does not reach the finish";
        Check(Status(applied) == "ok" && endsAt("200") && applied.value("message").toString().contains(note) &&
              applied.value("brief").toString().contains(note) && applied.value("data").toMap().value("no_finish").toBool(),
              "an open-ended window on a run without a finish did not end at the search end, said in reply and toast");
        Check(Status(Send(local, "undo last pass edit")) == "ok" && search.modifierPasses() == passesBefore,
              "the open-ended window was not one undo step");
        const auto guided = local.stageSpeech(local.begin(), phrase, 1.);
        Check(Status(guided) == "prepared", "an open-ended window on a run without a finish was not prepared");
        for (const auto &match : guided.value("data").toMap().value("passes").toList())
            local.visitGuidedPass(Ticket(guided), match.toMap().value("number").toInt(), match.toMap().value("id").toString());
        const auto finished = local.finishGuided(Ticket(guided));
        Check(Status(finished) == "ok" && endsAt("200") && finished.value("message").toString().contains(note) &&
              finished.value("brief").toString().contains(note),
              "the guided open-ended window did not end at the search end, said in reply and toast");
        Check(Status(Send(local, "undo last pass edit")) == "ok" && search.modifierPasses() == passesBefore,
              "the guided open-ended window was not one undo step");
        // Starting at that end leaves no time: say so in words, not "does not fit on the replay's 10 ms clock".
        LocalPassWindowPlan atEnd = openEnd;
        atEnd.startMs = 200;
        LocalIntent atEndIntent{LocalAction::PassWindow, {}};
        atEndIntent.passWindow = std::make_shared<const LocalPassWindowPlan>(atEnd);
        const auto atEndPhrase = QStringLiteral("passes from 200 ms");
        SetVoiceUnderstanding([=](const QJsonObject &req) {
            if (req.value("transcript").toString() != atEndPhrase) return AnswerLocalVoiceRequest(req);
            return QJsonObject{{"interface", 1}, {"id", req.value("id")}, {"context_revision", req.value("context_revision")},
                               {"kind", "program"},
                               {"steps", QJsonArray{QJsonObject{{"capability", VoiceCapabilityName(LocalAction::PassWindow)},
                                                                {"args", EncodeLocalIntent(atEndIntent)}}}}};
        });
        const auto noTime = Send(local, atEndPhrase);
        if (!noTime.value("message").toString().contains("there is no time left after it"))
            std::cerr << noTime.value("message").toString().toStdString() << "\n";
        Check(Status(noTime) == "blocked" && search.modifierPasses() == passesBefore &&
              noTime.value("message").toString() ==
                      "0.2 s is the end of the search, so there is no time left after it. "
                      "Extend the search or pick an earlier start.",
              "a window starting at the end of the search did not say so in words");
        UseReferenceVoiceUnderstanding();
        // A fixed target window ending before the new pass window: applied, and the reply says why Start is off.
        const auto targetBefore = search.evaluationTargetSettings();
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20"));
        const auto late = Send(local, QStringLiteral("set pass windows from 30ms until the next checkpoint"));
        const QString targetNote = "the target window ends at 0.02 s, before the new pass window, so Start is disabled "
                                   "until the target is extended";
        if (!late.value("message").toString().contains(targetNote))
            std::cerr << late.value("message").toString().toStdString() << " | " << late.value("brief").toString().toStdString() << "\n";
        Check(Status(late) == "ok" && !search.canStart() && late.value("message").toString().contains(targetNote) &&
              late.value("brief").toString().contains(targetNote),
              "a pass window after the target window's end did not say why Start is disabled");
        Check(Status(Send(local, "undo last pass edit")) == "ok" && search.modifierPasses() == passesBefore,
              "the late window was not one undo step");
        for (auto it = targetBefore.cbegin(); it != targetBefore.cend(); ++it)
            search.setEvaluationTargetSetting(it.key(), it.value().toString());
        search.setSimulationHorizonMs(horizonBefore);
        history.reset();
    }
    viewer.setCurrentTick(1);
    const auto pinned = local.begin();
    frames[4].checkpointsCollected = 0;
    viewer.addSearchRun(packs, replay, frames);
    viewer.setCurrentTick(1);
    Check(Status(local.submit(pinned, window)) == "stale" && search.modifierPasses() == originalPasses,
          "replace-in-place run redirected a pass window");
    const auto pending = local.stageSpeech(local.begin(), window, 1);
    Check(Status(pending) == "prepared", "required a real prepared window");
    search.setModifierPassSetting(0, "maxTimeMode", "horizon");
    const auto own = search.modifierPasses();
    Check(Status(local.finishGuided(Ticket(pending))) == "stale" && search.modifierPasses() == own,
          "a human setup edit was clobbered during window preparation");
    search.setWindowChain("pass:0", "white", true);
    const auto chained = search.modifierPasses();
    Check(Status(Send(local, window)) == "blocked" && search.modifierPasses() == chained,
          "linked windows silently edited adjacent controls");
    Check(Status(Send(local, "set pass windows from 500ms until the first checkpoint")) == "blocked" &&
          !search.running() && search.searchSerial() == originalSerial, "backwards window applied or scheduled a job");
    const auto priorTab = local.begin();
    fixture.tabs().newTab();
    const auto otherSetup = fixture.controller().setup()->values();
    Check(Status(local.submit(priorTab, window)) == "stale" && fixture.controller().setup()->values() == otherSetup &&
          search.modifierPasses() == chained, "window retargeted to a different tab");
    std::cout << "Replay: contextual choice and standalone pass window native revision, scope and Undo checks passed\n";
}

void CheckScopedWindowNative(const QString &packs, const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    search.setReplayPath(replay);
    search.setSimulationHorizonMs("20000");
    search.setPreviewExtentMs("20000");
    search.setBaseInputScript("0.00 press up\n");
    Check(Until([&]{ return viewer.loaded() && !viewer.loading() && !search.tas()->mapKey().isEmpty(); }),
          "scoped window native replay fixture did not load");
    std::vector<forevertas::SearchTimelineFrame> frames(1001);
    for (std::size_t n = 0; n < frames.size(); ++n) {
        frames[n].timeMs = static_cast<std::int64_t>(n) * 10;
        frames[n].checkpointsTotal = 2;
        frames[n].checkpointsCollected = n >= 870 ? 2 : n >= 320 ? 1 : 0;
    }
    viewer.addSearchRun(packs, replay, frames);
    viewer.setCurrentTick(450);
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    const auto before = BrakeFixture(search);
    history.reset();
    const auto setup = search.setup()->values();
    const auto base = search.baseInputScript();
    const auto job = search.searchSerial();
    QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
    const auto deny = Send(local, "for passes that write brake inputs, set the window from half a second before the next checkpoint to that checkpoint");
    Check(Status(deny)=="blocked" && writes.isEmpty() && search.setup()->values()==setup,
          "an included linked pass exposed a partial window");
    const auto scoped = QStringLiteral("For brake-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint");
    const auto ticket = local.begin();
    viewer.setCurrentTick(900);
    const auto dry = local.stageSpeech(ticket,scoped,1);
    const auto data = dry.value("data").toMap();
    const auto changes = data.value("passes").toList();
    Check(Status(dry)=="prepared" && data.value("min_ms")==8200 && data.value("checkpoint_ms")==8700 &&
          data.value("excluded")==1 && changes.size()==2 &&
          changes.at(0).toMap().value("number")==4 && changes.at(1).toMap().value("number")==5 &&
          writes.isEmpty(), "prepared row scope or repeated checkpoint identity became a guess");
    Check(Status(local.visitGuidedPass(Ticket(dry),3,"input-insertion"))=="stale",
          "excluded first matching row was reachable by guided scope");
    Check(Status(local.visitGuidedPass(Ticket(dry),4,"input-deletion"))=="staged" &&
          Status(local.visitGuidedPass(Ticket(dry),5,"existing-event-perturbation"))=="staged" && writes.isEmpty(),
          "backend guide wrote before the exact row set was complete");
    Check(Status(local.finishGuided(Ticket(dry)))=="ok" && writes.size()==1 &&
          !search.running() && search.searchSerial()==job && viewer.timeMs()==9000 && search.baseInputScript()==base,
          "scoped window applied more than one setup change or nudged playback/work");
    auto expected = before;
    for (const int index : {3,4}) {
        auto row = expected[index].toMap();
        auto settings = row.value("settings").toMap();
        settings.insert("minTimeMs","8200");
        settings.insert("maxTimeMs","8700");
        settings.insert("maxTimeMode","fixed");
        row.insert("settings",settings);
        expected[index]=row;
    }
    Check(search.modifierPasses()==expected && local.canUndoPassEdit(), "unrelated rows, flags or chain metadata changed");
    writes.clear();
    Check(Status(Send(local,"undo last pass edit"))=="ok" && search.setup()->values()==setup &&
          search.modifierPasses()==before && writes.size()==1 && !history.canUndo(), "scoped window Undo not exact/atomic");
    writes.clear();
    Check(history.redo() && search.modifierPasses()==expected && writes.size()==1 &&
          history.undo() && search.setup()->values()==setup && writes.size()==2,
          "scoped window redo/undo recreated passes or touched other setup");
    writes.clear();
    viewer.setCurrentTick(450);
    const auto armed = local.stageSpeech(local.begin(),scoped,1);
    Check(Status(armed)=="prepared", "scope race fixture failed to bind");
    search.setModifierPassEnabled(3,false);
    const auto human = search.modifierPasses();
    writes.clear();
    Check(Status(local.finishGuided(Ticket(armed)))=="stale" && writes.isEmpty() && search.modifierPasses()==human,
          "changed match scope leaked a write or overwrote a human change");
    for (int i=static_cast<int>(human.size())-1; i>=0; --i) search.removeModifierPass(i);
    search.addModifierPass("random-steering");
    viewer.setCurrentTick(450);
    const auto noMatch = search.setup()->values();
    writes.clear();
    const auto none = Send(local,scoped);
    Check(Status(none)=="ok" && none.value("brief")=="No matching pass windows to change." &&
          writes.isEmpty() && search.setup()->values()==noMatch &&
          search.searchSerial()==job && !search.running(), "absence of capability widened pass scope");
    std::cout << "Native scoped Brake pass range: 8.200–8.700s, explicit match exclusion, exact Undo/Redo, no job.\n";
}

void CheckWindowSequenceNative(const QString &packs, const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    Fixture fixture;
    auto &search = fixture.controller();
    auto &viewer = fixture.viewer();
    search.setReplayPath(replay);
    search.setSimulationHorizonMs("20000");
    search.setPreviewExtentMs("20000");
    search.setBaseInputScript("0.00 press up\n");
    Check(Until([&]{ return viewer.loaded() && !viewer.loading() && !search.tas()->mapKey().isEmpty(); }),
          "sequence native replay did not load");
    std::vector<forevertas::SearchTimelineFrame> frames(1001);
    for (std::size_t n = 0; n < frames.size(); ++n) {
        frames[n].timeMs = static_cast<std::int64_t>(n) * 10;
        frames[n].checkpointsTotal = 2;
        frames[n].checkpointsCollected = n >= 870 ? 2 : n >= 320 ? 1 : 0;
    }
    viewer.addSearchRun(packs,replay,frames);
    viewer.setCurrentTick(450);
    LocalControl local(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&viewer);
    local.bindHistory(&history);
    const auto before=BrakeFixture(search);
    history.reset();
    const auto setup=search.setup()->values();
    const auto base=search.baseInputScript();
    const auto job=search.searchSerial();
    const auto command=QStringLiteral("For brake-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint, then go to the window end.");
    QStringList modelOrder;
    QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
    QObject capture;
    QObject::connect(&search,&SearchController::modifierPassesChanged,&capture,[&] { modelOrder << "write"; });
    QObject::connect(&viewer,&forevertas::viewer::RaceViewerController::timeChanged,&capture,[&] {
        if (viewer.timeMs()==8700) modelOrder << "seek";
    });
    const auto stageRows=[&](const QString &ticket) {
        Check(Status(local.visitGuidedPass(ticket,4,"input-deletion"))=="staged" &&
              Status(local.visitGuidedPass(ticket,5,"existing-event-perturbation"))=="staged", "wrong scoped mutation rows");
    };
    const auto missingScene=local.stageSpeech(local.begin(),command,1);
    const auto missingTicket=Ticket(missingScene);
    Check(Status(missingScene)=="prepared" && !local.visitGuidedWindowNavigation(missingTicket),
          "timeline was admitted before predecessor pass controls");
    stageRows(missingTicket);
    Check(Status(local.finishGuided(missingTicket))=="stale" && writes.isEmpty() &&
          viewer.timeMs()==4500 && search.setup()->values()==setup, "missing native timeline visit triggered a write");
    const auto pinned=local.begin();
    viewer.setCurrentTick(900);
    const auto speech=local.stageSpeech(pinned,command,1);
    const auto ticket=Ticket(speech);
    Check(Status(speech)=="prepared" && speech.value("data").toMap().value("navigate_ms")==8700,
          "dependent seek changed with the playhead before release");
    stageRows(ticket);
    Check(local.visitGuidedWindowNavigation(ticket) && !local.visitGuidedWindowNavigation(ticket) &&
          writes.isEmpty() && viewer.timeMs()==9000, "the native timeline visit was not only a pending cue");
    const auto changed=local.finishGuided(ticket);
    Check(Status(changed)=="ok" && changed.value("data").toMap().value("jump_completed").toBool() &&
          modelOrder==QStringList{"write","seek"} && writes.size()==1 && viewer.timeMs()==8700 &&
          !viewer.playing() && !search.running() && search.searchSerial()==job && search.baseInputScript()==base,
          "observed native effects were not in dependency order");
    auto newRows=before;
    for (const int index : {3,4}) {
        auto row=newRows.at(index).toMap();
        auto options=row.value("settings").toMap();
        options.insert("minTimeMs","8200"); options.insert("maxTimeMs","8700"); options.insert("maxTimeMode","fixed");
        row.insert("settings",options); newRows[index]=row;
    }
    Check(search.modifierPasses()==newRows && history.canUndo() && local.canUndoPassEdit(),
          "sequence missed its intended settings transaction");
    writes.clear();
    Check(Status(Send(local,"undo last pass edit"))=="ok" && writes.size()==1 && viewer.timeMs()==8700 &&
          search.setup()->values()==setup && search.modifierPasses()==before && !history.canUndo(),
          "Undo did not restore just the settings, or navigated again");

    viewer.setCurrentTick(450);
    writes.clear(); modelOrder.clear();
    const auto aborted=local.stageSpeech(local.begin(),command,1);
    stageRows(Ticket(aborted));
    Check(local.visitGuidedWindowNavigation(Ticket(aborted)),"abort needs a real complete draft");
    local.cancel();
    Check(Status(local.finishGuided(Ticket(aborted)))=="stale" && writes.isEmpty() &&
          viewer.timeMs()==4500 && search.setup()->values()==setup, "cancel after visual preparation applied a step");

    bool replaced=false;
    const auto replacement=QObject::connect(&search,&SearchController::modifierPassesChanged,&capture,[&] {
        if (replaced || search.modifierPasses()!=newRows) return;
        replaced=true;
        frames[870].checkpointsCollected=1;
        viewer.addSearchRun(packs,replay,frames);  // same UI run ID, later pickup, different revision
    });
    const auto lost=Send(local,command);
    QObject::disconnect(replacement);
    Check(replaced && Status(lost)=="stale" && lost.value("brief")=="Jump cancelled · Edit restored" &&
          search.setup()->values()==setup && search.modifierPasses()==before && writes.size()==2 &&
          viewer.timeMs()!=8700 && !history.canUndo(), "failed dependent seek did not safely compensate its exact setup write");
    frames[870].checkpointsCollected=2;
    viewer.addSearchRun(packs,replay,frames);
    viewer.setCurrentTick(450);
    const auto setter=QStringLiteral("For brake-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint.");
    Check(Status(Send(local,setter))=="ok" && search.modifierPasses()==newRows,"could not prepare already-correct windows");
    writes.clear(); modelOrder.clear();
    const auto noChange=Send(local,command);
    Check(Status(noChange)=="ok" && noChange.value("data").toMap().value("changed")==0 &&
          modelOrder==QStringList{"seek"} && writes.isEmpty() && viewer.timeMs()==8700 &&
          Status(Send(local,"undo last pass edit"))=="ok" && search.setup()->values()==setup,
          "already-correct windows created an extra write/undo or prevented the requested seek");

    viewer.setCurrentTick(450);
    writes.clear(); modelOrder.clear();
    bool intervened=false;
    const auto concurrent=QObject::connect(&search,&SearchController::modifierPassesChanged,&capture,[&] {
        if (intervened || search.modifierPasses()!=newRows) return;
        intervened=true;
        search.setModifierPassSetting(3,"maxTimeMs","8800");
    });
    const auto conflicted=Send(local,command);
    QObject::disconnect(concurrent);
    Check(intervened && Status(conflicted)=="partial" && !conflicted.value("data").toMap().value("jump_completed").toBool() &&
          search.modifierPasses().at(3).toMap().value("settings").toMap().value("maxTimeMs")=="8800" &&
          viewer.timeMs()==4500 && !search.running() && search.searchSerial()==job,
          "concurrent human write was clobbered or partial success was hidden");
    std::cout << "Sequence native: window write → exact seek; only settings Undo; missing guide/cancel/stale refused; compensated replay replacement and preserved competing edit.\n";
}

#ifdef FOREVERTAS_LOCAL_VOICE
void CheckFirstRunNativeVoice(const QString &packs,const QString &model,const QString &samples,
                              const QString &unrelatedReplay) {
    using namespace forevertas;
    auto &prefs=AppPreferences::Instance();
    prefs.setPacksDirectory(QString{});
    const auto replay=QDir::cleanPath(QDir(packs).absoluteFilePath(
        QStringLiteral("../GameData/Tracks/Campaigns/Nations/White/A12-Speed.Replay.gbx")));
    const auto stock=QString::fromStdString(ExtractReplayInputScript(packs.toStdString(),replay.toStdString()));
    Check(!stock.isEmpty(),"installed guide fixture has no native inputs");
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &guide=GuidedRun::Instance();
        auto &tabs=fixture.tabs();
        auto *const sourceTab=tabs.current();
        auto *const sourceTas=sourceTab->tas();
        auto &source=*sourceTab->controller();
        source.setBaseInputScript(QStringLiteral("0.00 press left\n0.50 rel left\n"));
        source.setSimulationHorizonMs(QStringLiteral("23000"));
        const auto original=source.baseInputScript();
        const auto semanticSetup=[&] {
            auto values=sourceTab->setup()->values();
            const auto stableDefaults=[](const QVariantList &list) {
                QVariantList result;
                for (const auto &value:list) {
                    auto row=value.toMap();
                    // An unsaved/no-map tab can rematerialize only these
                    // native placeholder IDs when its Packs context loads.
                    // Geometry, roles and every other setup field are compared.
                    row.remove(QStringLiteral("id"));
                    row.remove(QStringLiteral("geometry"));  // transient render QObject, not the shape
                    result.append(row);
                }
                return result;
            };
            values.insert(QStringLiteral("targets/cuboids"),stableDefaults(source.cuboidTargets()->targets()));
            values.insert(QStringLiteral("targets/customVolumes"),stableDefaults(source.customVolumeTargets()->targets()));
            values.insert(QStringLiteral("targets/poses"),stableDefaults(source.poseTargets()->targets()));
            return values;
        };
        auto setup=semanticSetup();
        const auto sourceRevision=sourceTas->baseRevision();
        const auto sourceJob=source.searchSerial();
        const auto tabCount=tabs.count();
        Check(sourceTas && !sourceTas->stored() && !original.isEmpty() && original!=stock,
              "native proof needs a live unsaved input draft, not an already-saved guide");

        auto *const control=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *const voiceBar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *const card=FindVisual(window->contentItem(),"guideCard");
        auto *const menu=window->findChild<QObject *>("helpMenu");
        Check(control && voiceBar && card && menu && !guide.active() &&
              QMetaObject::invokeMethod(voiceBar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && voiceBar->property("runOnRelease").toBool();}),
              "ordinary built-in Guide Voice UI not available");
        const auto phrase=QStringLiteral("open the guided first run");
        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy receipts(control,&LocalControl::firstRunFinished);
        QSignalSpy ordinaryReady(&tabs,&TabManager::openReady), ordinaryFailed(&tabs,&TabManager::openFailed);
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        const auto unchanged=[&] {
            return tabs.current()==sourceTab && tabs.count()==tabCount && sourceTab->tas()==sourceTas &&
                !sourceTas->stored() && source.baseInputScript()==original &&
                sourceTas->baseRevision()==sourceRevision && semanticSetup()==setup &&
                source.searchSerial()==sourceJob && !guide.active();
        };

        // A missing installation and a canceled read cannot touch either tab.
        Check(Status(Send(*control,phrase))=="blocked" && unchanged() && !guide.opening(),
              "missing packs opened or changed the source draft");
        prefs.setPacksDirectory(packs);
        // Installing the already-authorized Packs path makes the existing
        // source models rematerialize their default targets on a timer.
        QTest::qWait(300);
        setup=semanticSetup();
        Check(unchanged(),"ordinary Packs selection displaced the draft before Guide started");
        auto pending=Send(*control,phrase);
        Check(Status(pending)=="accepted" && control->firstRunPending() && guide.opening() && unchanged(),
              "built-in open did not wait for its own file reader");
        control->cancel();
        Check(!control->firstRunPending() && !guide.opening() && unchanged() && receipts.isEmpty(),
              "cancelled native file read opened or changed the draft");

        // Prepare, but do not open, a genuine different replay in parallel.
        // Its natural file-picker openReady signal would open the replay in
        // this draft if a real user asked for that separate action.
        QVariantMap unrelatedPlan;
        QString otherError;
        bool otherDone=false;
        tabs.planFileOpen(unrelatedReplay,[&](const QVariantMap &plan,const QString &error) {
            unrelatedPlan=plan;otherError=error;otherDone=true;
        },false);
        pending=Send(*control,phrase);
        Check(Status(pending)=="accepted" && control->firstRunPending(),"second exact guide request not pending");
        source.setConditionScript(QStringLiteral("y >= 4"));
        const auto afterHumanEdit=semanticSetup();
        const bool quiet=Until([&]{return !control->firstRunPending() && !guide.opening() && otherDone;},10000);
        const auto afterBoth=semanticSetup();
        if (afterBoth!=afterHumanEdit) {
            for (auto it=afterBoth.cbegin();it!=afterBoth.cend();++it)
                if (afterHumanEdit.value(it.key())!=it.value())
                    std::cout << "Guide native: source setup key changed " << it.key().toStdString() << "\n";
        }
        Check(quiet && tabs.count()==tabCount && tabs.current()==sourceTab && !guide.active() &&
              otherError.isEmpty() && ordinaryReady.isEmpty() && ordinaryFailed.isEmpty() &&
              source.conditionScript()==QStringLiteral("y >= 4") && afterBoth==afterHumanEdit,
              "a stale guide or different native replay changed the source");
        Check(QFileInfo(unrelatedPlan.value("path").toString()).canonicalFilePath()==
              QFileInfo(unrelatedReplay).canonicalFilePath() && unrelatedPlan.value("hasInputs").toBool(),
              "independent file plan did not retain its own actual replay identity");
        setup=afterHumanEdit;  // the human's new values, not the preflight-era snapshot
        Check(unchanged(),"the original unsaved draft was not preserved after independent opens");
        ordinaryReady.clear(); ordinaryFailed.clear();

        auto feed=[&](const char *name,int count) {
            QFile f(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(f.open(QFile::ReadOnly),"missing offline Guide fixture");
            const auto body=f.readAll();
            proposed.clear(); failed.clear();
            Check(body.size()>32000 && body.size()%2==0 && voice.beginStream(),"couldn't start offline Guide audio");
            QElapsedTimer pace; pace.start();
            for (qsizetype offset=0;offset<body.size();offset+=1280) {
                Check(voice.feedPcm(body.mid(offset,1280)),"Guide PCM queue overflow");
                const auto deadline=std::min(body.size(),offset+1280)/32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1,deadline-pace.elapsed())));
                Check(tabs.count()==count && !control->firstRunPending() && receipts.isEmpty(),
                      "unfinished local speech opened or began preparing a tab");
            }
            QElapsedTimer release; release.start();
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "release had no bounded recognition outcome");
            std::cout << "Guide PCM " << name << ": "
                      << (proposed.isEmpty()?QString():proposed.first().at(0).toString()).toStdString()
                      << " (" << (proposed.isEmpty()?0.:proposed.first().at(1).toDouble())
                      << "), " << release.elapsed() << " ms to proposal\n" << std::flush;
        };
        for (const auto *bad : {"cancelled","wrongGuide","noGuide"}) {
            receipts.clear();
            feed(bad,tabCount);
            Check(receipts.isEmpty() && !control->firstRunPending() && !guide.opening() && unchanged(),
                  "unsupported or corrected spoken guide opened a tab");
        }
        // Escape while Help is actually open precedes even native loading.
        receipts.clear();
        feed("openGuide",tabCount);
        Check(Until([&]{return menu->property("opened").toBool() && trail->property("active").toBool();}),
              "cursor never opened the real Help menu");
        QTest::keyClick(window,Qt::Key_Escape);
        Check(Until([&]{return !menu->property("visible").toBool() && !trail->property("active").toBool();}) &&
              unchanged() && !control->firstRunPending() && receipts.isEmpty(),
              "Escape opened a guide or left the voice-owned Help menu visible");

        QStringList newIds;
        auto inspect=[&](int count,bool guided) -> TabSession * {
            const bool terminal=Until([&]{
                if (!receipts.isEmpty() && Status(receipts.last().at(0).toMap())!="accepted") return true;
                const auto ui=voiceBar->property("outcome").toMap();
                return Status(ui)=="blocked" || Status(ui)=="cancelled" || Status(ui)=="invalid" || Status(ui)=="proposal";
            },34000);
            auto *const tab=tabs.current();
            const auto state=receipts.isEmpty()?QVariantMap{}:receipts.last().at(0).toMap();
            const bool ready=state.value("data").toMap().value("preview_ready").toBool();
            std::cout << "Guide native: " << terminal << "/" << ready << ", tabs " << tabs.count()
                      << ", reply " << voiceBar->property("reply").toString().toStdString()
                      << ", cues " << beforeTrail.size() << "/" << afterTrail.size() << "\n" << std::flush;
            Check(terminal && ready && tabs.count()==count+1 && tab && tab!=sourceTab && tab->tas()!=sourceTas &&
                  !newIds.contains(tab->id()) && tab->tas()->baseScript()==stock &&
                  tab->viewer()->previewInputScript()==stock && tab->viewer()->selectedRunId()=="preview" &&
                  tab->viewer()->localCheckpointTime(0,false)==6380 &&
                  QFileInfo(tab->viewer()->loadedReplayPath()).canonicalFilePath()==QFileInfo(replay).canonicalFilePath() &&
                  guide.showingSample(tab) && guide.step()==0 && guide.problem().isEmpty() && card->isVisible() &&
                  !tab->controller()->running() && !popup->property("visible").toBool() &&
                  !sourceTas->stored() && sourceTab->tas()==sourceTas && source.baseInputScript()==original &&
                  sourceTas->baseRevision()==sourceRevision && semanticSetup()==setup &&
                  source.searchSerial()==sourceJob && ordinaryReady.isEmpty() && ordinaryFailed.isEmpty(),
                  "the actual native Guide/selected run, original draft, or unrelated opener did not match");
            const auto target=tab->controller()->evaluationTargetId();
            const auto passes=tab->controller()->modifierPasses();
            Check(target==QLatin1String(kPreciseFinishTimeEvaluationId) && passes.size()==3 &&
                  tab->controller()->simulationHorizonMs()=="20000","ordinary guide setup was not applied to its own tab");
            for (const auto &row:passes) {
                const auto s=row.toMap().value("settings").toMap();
                Check(s.value("minTimeMs").toString()=="15000" && s.value("maxTimeMs").toString()=="19000",
                      "guide's actual stock search window is not 15-19 seconds");
            }
            if (guided) {
                QStringList actual;
                int firstPaint=0, itemPaint=0;
                for (const auto &event:afterTrail) {
                    const auto name=event.at(0).toString();
                    actual<<name;
                    if (name=="open-help-guide") firstPaint=event.at(2).toInt();
                    if (name=="apply:guide.open_first") itemPaint=event.at(2).toInt();
                }
                Check(actual==QStringList{"open-help-guide","apply:guide.open_first","guide-preflight"} &&
                      beforeTrail.size()==3 && firstPaint>0 && itemPaint>firstPaint,
                      "Help and its actual Guide control did not paint before beginning native file preflight");
            }
            newIds<<tab->id();
            return tab;
        };
        for (const char *sample:{"openGuide","namedGuide"}) {
            if (tabs.current()!=sourceTab) tabs.setCurrentIndex(tabs.indexOf(sourceTab->id()));
            beforeTrail.clear(); afterTrail.clear(); receipts.clear();
            const int count=tabs.count();
            feed(sample,count);
            auto *const guideTab=inspect(count,true);
            Check(Status(Send(*control,phrase))=="blocked" && tabs.current()==guideTab && tabs.count()==count+1 &&
                  guide.step()==0,"an already open guide was silently restarted or duplicated");
            guide.close();
        }

        // A playing native source is never foreground-interrupted by Guide.
        auto *const playing=tabs.current();
        playing->viewer()->play();
        Check(playing->viewer()->playing() && Status(Send(*control,phrase))=="blocked" &&
              tabs.current()==playing && playing->viewer()->playing() && !guide.active(),
              "Guide paused or replaced the playing source");
        playing->viewer()->pause();
        tabs.setCurrentIndex(tabs.indexOf(sourceTab->id()));
        beforeTrail.clear(); afterTrail.clear(); receipts.clear();
        const auto previous=tabs.count();
        Check(QMetaObject::invokeMethod(popup,"open") &&
              Until([&]{return popup->property("ticket").toString().size()>0;}),
              "ordinary native typed guide palette unavailable");
        auto *const field=window->activeFocusItem();
        Check(field && field->objectName()=="localCommandField" &&
              field->setProperty("text",QStringLiteral("start the guided first run")) &&
              QMetaObject::invokeMethod(popup,"send"),"typed guide request did not reach the native backend");
        inspect(previous,false);
        Check(beforeTrail.isEmpty() && !menu->property("visible").toBool(),"typed palette spoofed a voice cursor");
        guide.close();
        std::cout << "Guide native: installed A12, exact stock inputs and checkpoint, real first step, independent source drafts.\n";
    });
}

void CheckReplayPlaybackSequenceVoice(const QString &packs,const QString &model,const QString &samples) {
    using namespace forevertas;
    using forevertas::viewer::RaceViewerController;
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &tabs=fixture.tabs();
        auto &guide=GuidedRun::Instance();
        guide.start();
        Check(Until([&]{return !guide.opening();}) && guide.active() && guide.problem().isEmpty(),
              "stock A12 playback test could not open the native guide");
        guide.close();
        auto *const tab=tabs.current();
        auto &view=*tab->viewer();
        auto &search=*tab->controller();
        const auto base=search.baseInputScript();
        Check(Until([&]{return view.localSettledInputPreviewSerial(base) && view.localCheckpointTime(0,false)==6380;}),
              "stock A12 playback source didn't settle");
        auto *const dock=FindVisual(window->contentItem(),"dockSpace");
        auto *const bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *const control=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        Check(dock && bar && control &&
              QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && bar->property("runOnRelease").toBool();}),
              "normal local speech controls unavailable");
        for (const auto *id:{"inputs","playback"})
            Check(QMetaObject::invokeMethod(dock,"setOpen",Q_ARG(QVariant,QVariant(id)),Q_ARG(QVariant,QVariant(true))),
                  "native Inputs/Playback panel unavailable");
        const auto setup=tab->setup()->values();
        const auto job=search.searchSerial();
        const auto rev=tab->tas()->baseRevision();
        const auto epoch=view.localSettledInputPreviewSerial(base);
        const auto run=view.localReplayEventSnapshot().identity;
        const auto count=tabs.count();
        const auto command=QStringLiteral("jump to half a second before the first checkpoint then play");
        auto unchanged=[&]{
            return tabs.current()==tab && tabs.count()==count && base==search.baseInputScript() &&
                rev==tab->tas()->baseRevision() && tab->setup()->values()==setup && search.searchSerial()==job &&
                !search.running() && view.localSettledInputPreviewSerial(base)==epoch &&
                view.localReplayEventSnapshot().identity==run;
        };
        auto reset=[&] { view.pause(); view.setCurrentTick(123); };
        reset();
        auto plan=control->stageSpeech(control->begin(),command,1.);
        const auto firstTicket=Ticket(plan);
        Check(Status(plan)=="prepared" && view.timeMs()==1230 && !view.playing() &&
              !control->visitGuidedReplaySequence(firstTicket,true),
              "second stage admitted before real timeline seek");
        Check(Status(control->finishGuided(firstTicket))=="stale" && view.timeMs()==1230 && !view.playing(),
              "finish could play without both visible controls");
        plan=control->stageSpeech(control->begin(),command,1.);
        Check(control->visitGuidedReplaySequence(Ticket(plan),false) && view.timeMs()==5880 && !view.playing(),
              "native first cursor permit did not move to a paused verified tick");
        control->cancel();
        Check(view.timeMs()==1230 && !view.playing() && unchanged() &&
              !control->visitGuidedReplaySequence(Ticket(plan),true),
              "owned cancel failed to restore clock or admitted stale Play");
        plan=control->stageSpeech(control->begin(),command,1.);
        Check(control->visitGuidedReplaySequence(Ticket(plan),false),"could not stage human takeover check");
        view.setCurrentTick(789);
        control->cancel();
        Check(view.timeMs()==7890 && !view.playing() && unchanged(),
              "cancel clobbered an intervening user's playhead");
        reset();
        plan=control->stageSpeech(control->begin(),command,1.);
        Check(control->visitGuidedReplaySequence(Ticket(plan),false) &&
              control->visitGuidedReplaySequence(Ticket(plan),true),"two native control stages did not admit");
        view.setCurrentTick(123);
        Check(Status(control->finishGuided(Ticket(plan)))!="ok" && !view.playing() && view.timeMs()==1230,
              "Play ran at an unowned cursor after intervening motion");
        const auto end=Send(*control,QStringLiteral("go to the finish then play"));
        Check(Status(end)=="blocked" && view.timeMs()==1230 && !view.playing() && unchanged(),
              "native Play wrapped exact finish to the beginning");
        const auto direct=Send(*control,QStringLiteral("put the race at the checkpoint time, then resume playback"));
        Check(Status(direct)=="ok" && direct.value("data").toMap().value("seek_ms")==6380 &&
              view.timeMs()==6380 && view.playing() && unchanged(),
              "explicit typed dependent route did not do both native actions");
        reset();

        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        auto frameOf=[](const QSignalSpy &spy,QLatin1String key){
            for (const auto &event:spy) if (event.at(0).toString()==key) return event.at(2).toInt();
            return -1;
        };
        qint64 expected=-1, sought=-1, started=-1, seekAfterRelease=-1, playAfterRelease=-1;
        int seekCue=-1, playCue=-1;
        QElapsedTimer release;
        const auto seekObserve=QObject::connect(&view,&RaceViewerController::timeChanged,window,[&]{
            if (expected>=0 && view.timeMs()==expected && !view.playing() && sought<0) {
                sought=view.timeMs();
                seekAfterRelease=release.isValid() ? release.elapsed() : -1;
                seekCue=frameOf(beforeTrail,QLatin1String("replay-sequence-seek"));
            }
        });
        const auto playObserve=QObject::connect(&view,&RaceViewerController::playbackChanged,window,[&]{
            if (expected>=0 && view.playing()) {
                started=view.timeMs();
                playAfterRelease=release.isValid() ? release.elapsed() : -1;
                playCue=frameOf(beforeTrail,QLatin1String("replay-sequence-play"));
            }
        });
        auto feed=[&](const char *name,int wanted) {
            release.invalidate();
            reset();expected=wanted;sought=started=seekAfterRelease=playAfterRelease=-1;seekCue=playCue=-1;
            QFile f(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(f.open(QFile::ReadOnly),"offline playback sequence sample missing");
            const auto pcm=f.readAll();
            beforeTrail.clear();afterTrail.clear();proposed.clear();failed.clear();
            Check(pcm.size()>32000 && pcm.size()%2==0 && voice.beginStream(),"couldn't start offline PCM");
            QElapsedTimer clock; clock.start();
            for (qsizetype offset=0;offset<pcm.size();offset+=1280) {
                Check(voice.feedPcm(pcm.mid(offset,1280)),"playback sequence PCM overflow");
                QTest::qWait(static_cast<int>(std::max<qint64>(1,std::min(pcm.size(),offset+1280)/32-clock.elapsed())));
                Check(view.timeMs()==1230 && !view.playing() && unchanged() && beforeTrail.isEmpty(),
                      "unreleased audio sought, played, selected tab, edited setup or started a job");
            }
            release.start();
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "playback release missed the recognition deadline");
            const auto heard=proposed.isEmpty()?QString():proposed.first().at(0).toString();
            const auto score=proposed.isEmpty()?0.:proposed.first().at(1).toDouble();
            const auto recognitionMs=release.elapsed();
            if (wanted>=0) {
                Check(Until([&]{return Status(bar->property("outcome").toMap())=="ok" &&
                                      view.playing() && view.timeMs()>wanted;},5500),
                      "verified native playback never started/advanced");
                const auto data=bar->property("outcome").toMap().value("data").toMap();
                Check(data.value("seek_ms")==wanted && data.value("playback_started").toBool() &&
                      sought==wanted && started==wanted && seekCue>=0 && playCue>seekCue &&
                      seekAfterRelease>=recognitionMs-12 && playAfterRelease>seekAfterRelease &&
                      frameOf(afterTrail,QLatin1String("replay-sequence-seek"))==seekCue &&
                      frameOf(afterTrail,QLatin1String("replay-sequence-play"))==playCue &&
                      frameOf(afterTrail,QLatin1String("native-commit"))>=playCue && unchanged(),
                      "the actual native move/play preceded either painted cursor stage or used the wrong clock");
            } else {
                QTest::qWait(750);
                Check(view.timeMs()==1230 && !view.playing() && !search.running() && unchanged(),
                      "negative/corrected compound triggered a real seek or playback");
            }
            Check(!popup->property("visible").toBool() && unchanged(),"Voice opened an editor or changed another native context");
            std::cout << "Replay sequence PCM " << name << ": " << heard.toStdString()
                      << " (" << score << "), " << recognitionMs << " ms to proposal; actual "
                      << sought << "/" << started << " ms, paint frames " << seekCue << "/" << playCue
                      << "; release to seek/play " << seekAfterRelease << "/" << playAfterRelease << " ms\n" << std::flush;
        };
        for (const auto *bad:{"cancelled","job","finish"}) feed(bad,-1);
        feed("offset",5880);
        feed("next",6380);
        feed("pauseBetween",6380);
        QObject::disconnect(seekObserve);QObject::disconnect(playObserve);
        reset();
        std::cout << "Replay sequence native: stock A12 exact timed seek then native playback; state and guard checks passed.\n";
    });
}

void CheckCheckpointComparisonVoice(const QString &packs,const QString &model,const QString &samples) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &tabs=fixture.tabs();
        auto &guide=GuidedRun::Instance();
        guide.start();
        Check(Until([&]{return !guide.opening();}) && guide.active() && guide.problem().isEmpty(),
              "stock A12 comparison source failed to open");
        guide.close();
        auto *const tab=tabs.current();
        auto &search=*tab->controller();
        auto &view=*tab->viewer();
        auto *const history=tabs.history();
        const auto base=search.baseInputScript();
        Check(Until([&]{return view.localSettledInputPreviewSerial(base) && view.localCheckpointTime(0,false)==6380;}) &&
              !search.validationSeed(),"stock exact A12 reference did not settle");
        SearchRequest request{packs.toStdString(),search.replayPath().toStdString()};
        request.backend=PhysicsBackend::OptimizedCpu;
        request.simulationHorizonMs=23000;
        auto donor=ParseInputScript(base.toStdString());
        Check(bool(donor) && !donor.commands.empty(),"stock donor inputs did not parse");
        for (auto &command:donor.commands) if (command.userTimeMs>=0) command.userTimeMs+=120;
        request.baseInputCommands=std::move(donor.commands);
        for (auto &pass:request.modifiers) {
            pass.settings["minTimeMs"]="10000";
            pass.settings["maxTimeMs"]="12000";
        }
        auto velocity=FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings;
        velocity["minTimeMs"]="0";velocity["maxTimeMs"]="23000";velocity["mode"]="total";
        request.evaluationTarget={kVelocityEvaluationId,velocity};
        SearchRunControl bound;
        bound.iterationLimit=2;bound.sampleBestTimeline=false;
        const auto saved=RunSearch(request,&bound);
        Check(saved.iterations==2 && !saved.bestInputs.empty() && std::isfinite(saved.bestScore),
              "no genuinely completed result was available for the test");
        SearchTags origin;
        origin.tasId=tab->tas()->id();origin.tasName=tab->tas()->name();
        origin.tabId=tab->id();origin.tabName=tab->name();origin.searchId=1;
        origin.mapKey=tab->tas()->mapKey();origin.mapName=tab->tas()->mapName();
        const auto archive=SearchSessionStore::Create(request,origin);
        SearchSessionStore::SaveCycle(archive,request,1,saved,tab->tas()->baseRevision());
        SearchSessionStore::SaveCycle(archive,request,2,saved,tab->tas()->baseRevision());
        SearchLiveUpdate aborted;
        aborted.bestScore=saved.bestScore;aborted.bestInputs=saved.bestInputs;aborted.iterations=saved.iterations;
        SearchSessionStore::SaveAbortedCycle(archive,request,3,aborted,tab->tas()->baseRevision());

        auto *const panel=FindVisual(window->contentItem(),"historyPanel");
        auto *const dock=FindVisual(window->contentItem(),"dockSpace");
        auto *const bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *const control=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        Check(panel && dock && bar && control &&
              QMetaObject::invokeMethod(dock,"setOpen",Q_ARG(QVariant,QVariant("history")),Q_ARG(QVariant,QVariant(true))) &&
              QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && bar->property("runOnRelease").toBool();}),
              "ordinary History/Voice UI is not available");
        QVariant shown;
        Check(QMetaObject::invokeMethod(dock,"selectShownPanel",Q_RETURN_ARG(QVariant,shown),Q_ARG(QVariant,QVariant("history"))) &&
              shown.toBool(),"ordinary History panel not shown");
        OpenHistoryGroup(history, panel, archive.directory);
        Check(Until([&]{return history->indexOf(archive.directory,3)>=0;}),"the completed/aborted fixture rows were not loaded");
        auto choose=[&](int restart,bool preview) {
            const int index=history->indexOf(archive.directory,restart);
            Check(index>=0 && QMetaObject::invokeMethod(panel,"choose",Q_ARG(QVariant,QVariant(index)),
                         Q_ARG(QVariant,QVariant(preview))) &&
                  search.selectedSessionDirectory()==archive.directory && search.selectedCycleRestart()==restart,
                  "explicit native History selection failed");
            if (preview)
                Check(Until([&]{return view.localSettledInputPreviewSerial(search.selectedInputsText(),true).has_value();}),
                      "exact selected History preview did not settle");
        };
        const auto question=QStringLiteral(
            "How far ahead was the selected History run at the first checkpoint compared with the loaded Comparison car?");
        const auto unnamed=QStringLiteral("How far ahead was the selected History run at the first checkpoint?");
        auto noMeasurement=[](const QVariantMap &reply) {
            return !reply.value("data").toMap().contains("delta_ms") && Status(reply)!="ok";
        };
        Check(search.selectHistoryRow(archive.directory,1) && noMeasurement(Send(*control,question)),
              "automatic native History follow was taken as explicit selection");
        choose(1,true);
        Check(noMeasurement(Send(*control,question)) && !view.localSettledComparisonSerial(),
              "query loaded or implicitly chose a reference");
        // This is the ordinary existing user-side Compare operation with a
        // known installed file; none of the comparison queries may load one.
        view.loadComparison(search.replayPath());
        Check(Until([&]{return view.localSettledComparisonSerial().has_value();}),
              "native preloaded same-map Comparison car unavailable");
        choose(3,false);
        Check(noMeasurement(Send(*control,question)),"an aborted selected row gave a clock comparison");
        choose(1,true);
        const auto oldTicket=control->begin();
        choose(2,true);
        Check(Status(control->submit(oldTicket,question))=="stale","History selection changed but the old ticket answered");
        choose(1,true);
        const auto oldPreview=control->begin();
        view.refreshInputPreview();
        Check(Status(control->submit(oldPreview,question))=="stale" &&
              Until([&]{return view.localSettledInputPreviewSerial(search.selectedInputsText(),true).has_value();}),
              "same-script pending/remade preview qualified an old ticket");
        const auto oldRef=control->begin();
        view.loadComparison(search.replayPath());
        Check(Status(control->submit(oldRef,question))=="stale" &&
              Until([&]{return view.localSettledComparisonSerial().has_value();}),
              "same-path reference remake passed as the old Comparison car");
        Check(Status(Send(*control,unnamed))=="clarify","unnamed reference was silently guessed");
        const auto clarifyTicket=control->begin();
        choose(2,true);
        Check(noMeasurement(control->submit(clarifyTicket,QStringLiteral("the comparison car"))),
              "a clarification reply moved to a different selected row");
        choose(1,true);
        view.pause();
        view.setCurrentTick(123);
        const auto epoch=view.localSettledInputPreviewSerial(search.selectedInputsText(),true);
        const auto comparison=view.localSettledComparisonSerial();
        const auto playhead=view.timeMs();
        const auto setup=tab->setup()->values();
        const auto job=search.searchSerial();
        const auto tabCount=tabs.count();
        const auto rev=tab->tas()->baseRevision();
        auto stable=[&]{
            return tabs.current()==tab && tabs.count()==tabCount && view.timeMs()==playhead &&
                !view.playing() && view.selectedRunId()=="preview" && view.previewingHistory() &&
                view.localSettledInputPreviewSerial(search.selectedInputsText(),true)==epoch &&
                view.localSettledComparisonSerial()==comparison && search.selectedCycleRestart()==1 &&
                search.baseInputScript()==base && tab->setup()->values()==setup &&
                tab->tas()->baseRevision()==rev && search.searchSerial()==job && !search.running();
        };
        auto verify=[&](const QVariantMap &receipt) {
            const auto data=receipt.value("data").toMap();
            Check(Status(receipt)=="ok" && data.value("history_ms")==6500 && data.value("comparison_ms")==6380 &&
                  data.value("delta_ms")==-120 && data.value("clock")=="sampled_viewer_pickup" &&
                  receipt.value("brief").toString().contains("behind") && stable(),
                  "actual A12 sampled clocks, signed answer, or read-only scope incorrect");
        };
        verify(Send(*control,question));

        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        auto feed=[&](const char *name) {
            QFile f(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(f.open(QFile::ReadOnly),"offline checkpoint comparison sample unavailable");
            const auto pcm=f.readAll();
            proposed.clear();failed.clear();
            Check(pcm.size()>32000 && pcm.size()%2==0 && voice.beginStream(),"couldn't start local PCM");
            QElapsedTimer clock; clock.start();
            for (qsizetype offset=0;offset<pcm.size();offset+=1280) {
                Check(voice.feedPcm(pcm.mid(offset,1280)),"checkpoint comparison PCM overflow");
                QTest::qWait(static_cast<int>(std::max<qint64>(1,std::min(pcm.size(),offset+1280)/32-clock.elapsed())));
                Check(stable() && Status(bar->property("outcome").toMap()).isEmpty(),
                      "unfinished read altered/reported the active state");
            }
            QElapsedTimer release;release.start();
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "release did not have a bounded recognition outcome");
            std::cout << "Compare PCM " << name << ": "
                      << (proposed.isEmpty()?QString():proposed.first().at(0).toString()).toStdString()
                      << " (" << (proposed.isEmpty()?0.:proposed.first().at(1).toDouble()) << "), "
                      << release.elapsed() << " ms to proposal\n" << std::flush;
            Check(stable() && beforeTrail.isEmpty() && afterTrail.isEmpty() && !popup->property("visible").toBool(),
                  "read-only Voice navigated, used cursor, or opened a typed editor");
            return bar->property("outcome").toMap();
        };
        for (const auto *bad:{"baseReference","finishClock","cancelled","noPending"})
            Check(noMeasurement(feed(bad)),"wrong/corrected or unbound answer measured a split");
        verify(feed("ahead"));
        verify(feed("comparison"));
        Check(Status(feed("unspecified"))=="clarify","an unnamed comparison did not ask a compact reference question");
        verify(feed("referenceReply"));
        std::cout << "Compare native: History 6500 ms vs. explicitly loaded Comparison 6380 ms; -120 ms; no changes.\n";
    });
}

void CheckOpenedReplaySequence(const QString &packs,const QString &model,const QString &samples) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &tabs=fixture.tabs();
        auto &guide=GuidedRun::Instance();
        guide.start();
        Check(Until([&]{return !guide.opening();}) && guide.active() && guide.problem().isEmpty(),
              "stock A12 fixture failed to open");
        guide.close();
        auto *const a12=tabs.current();
        auto &a12Source=*a12->controller();
        auto &a12View=*a12->viewer();
        Check(Until([&]{return a12View.loaded() && a12View.localCheckpointTime(0,false)==6380 &&
                              a12View.localSettledInputPreviewSerial(a12Source.baseInputScript());}),
              "installed A12 input run did not settle with its real pickup");
        const auto stock=a12Source.baseInputScript();
        const auto donor=QStringLiteral("0.00 press up\n0.50 press left\n0.90 rel left\n");

        // A genuine bounded native search records each saved fixture.
        // On valid runs it may perturb only a later part of the track.
        auto save=[&](TabSession &session,const QString &base,int horizon,int from) {
            SearchRequest request{packs.toStdString(),session.controller()->replayPath().toStdString()};
            request.backend=PhysicsBackend::OptimizedCpu;
            request.validationSeed=session.controller()->validationSeed();
            request.simulationHorizonMs=static_cast<std::uint32_t>(horizon);
            const auto parsed=ParseInputScript(base.toStdString());
            Check(bool(parsed),"installed input fixture did not parse");
            request.baseInputCommands=parsed.commands;
            for (auto &row:request.modifiers) {
                row.settings["minTimeMs"]=std::to_string(from);
                row.settings["maxTimeMs"]=std::to_string(horizon-10);
            }
            auto target=FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings;
            target["minTimeMs"]="0";target["maxTimeMs"]=std::to_string(horizon);target["mode"]="total";
            request.evaluationTarget={kVelocityEvaluationId,target};
            SearchRunControl bound;
            bound.iterationLimit=12;
            bound.sampleBestTimeline=false;
            const auto result=RunSearch(request,&bound);
            Check(result.iterations==12 && !result.bestInputs.empty() && std::isfinite(result.bestScore),
                  "fixture is not a genuinely completed CPU result");
            SearchTags tags;
            tags.tasId=session.tas()->id();tags.tasName=session.tas()->name();
            tags.tabId=session.id();tags.tabName=session.name();tags.searchId=1;
            tags.mapKey=session.tas()->mapKey();tags.mapName=session.tas()->mapName();
            const auto saved=SearchSessionStore::Create(request,tags);
            SearchSessionStore::SaveCycle(saved,request,1,result,session.tas()->baseRevision());
            return saved.directory;
        };
        a12Source.setBaseInputScript(donor);
        const auto good=save(*a12,stock,20000,15000);
        const auto noPickup=save(*a12,donor,20000,15000);
        const auto expected=SearchSessionStore::Inputs(good,SearchSessionStore::Cycle(good,1).value("inputFile").toString());
        Check(!expected.isEmpty() && expected!=a12Source.baseInputScript(),"the saved input fixture equals its source draft");
        const auto sourceSetup=a12->setup()->values();
        const auto sourceRev=a12->tas()->baseRevision();
        auto *const panel=FindVisual(window->contentItem(),"historyPanel");
        auto *const dock=FindVisual(window->contentItem(),"dockSpace");
        auto *const bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *const control=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *const history=tabs.history();
        Check(panel && dock && bar && control && history &&
              QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && bar->property("runOnRelease").toBool();}),
              "normal local History Voice is unavailable");
        for (const auto *id:{"history","inputs"})
            Check(QMetaObject::invokeMethod(dock,"setOpen",Q_ARG(QVariant,QVariant(id)),Q_ARG(QVariant,QVariant(true))),
                  "ordinary native History or Inputs panel could not open");
        auto choose=[&](TabSession *source,const QString &directory) {
            tabs.setCurrentIndex(tabs.indexOf(source->id()));
            QVariant shown;
            Check(QMetaObject::invokeMethod(dock,"selectShownPanel",Q_RETURN_ARG(QVariant,shown),
                      Q_ARG(QVariant,QVariant("history"))) && shown.toBool(),"ordinary History panel not shown");
            OpenHistoryGroup(history, panel, directory);
            Check(Until([&]{return history->indexOf(directory,1)>=0;}) &&
                  QMetaObject::invokeMethod(panel,"choose",Q_ARG(QVariant,QVariant(history->indexOf(directory,1))),
                                            Q_ARG(QVariant,QVariant(true))),
                  "explicit native selected row unavailable");
            auto &state=*source->controller();
            auto &view=*source->viewer();
            Check(Until([&]{return state.selectedSessionDirectory()==directory && state.selectedCycleRestart()==1 &&
                                  view.localSettledInputPreviewSerial(state.selectedInputsText(),true);}),
                  "native History input preview did not settle");
            view.pause();
            view.setCurrentTick(123);
        };
        const auto command=QStringLiteral("open the selected completed history result in a new tab then go to its first checkpoint");
        const int baseCount=tabs.count();
        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy replies(control,&LocalControl::historyCopyFinished);
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        choose(a12,good);
        const auto stale=control->stageSpeech(control->begin(),command,1);
        Check(Status(stale)=="prepared","confirmed selected result did not prepare before the cursor");
        choose(a12,noPickup);
        Check(Status(control->finishGuided(Ticket(stale)))=="stale" && tabs.count()==baseCount,
              "pre-open plan retargeted to a different completed row");
        choose(a12,good);
        const auto pending=Send(*control,command);
        Check(Status(pending)=="accepted" && control->historyCopyPending(),"expected real asynchronous preflight");
        control->cancel();
        Check(!control->historyCopyPending() && tabs.count()==baseCount,"cancel before open created a copy");

        auto feed=[&](const char *name,int expectedCount) {
            QFile f(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(f.open(QFile::ReadOnly),"offline dependent-action sample missing");
            const auto pcm=f.readAll();
            replies.clear(); beforeTrail.clear(); afterTrail.clear(); proposed.clear();failed.clear();
            Check(pcm.size()>32000 && pcm.size()%2==0 && voice.beginStream(),"couldn't start offline PCM");
            QElapsedTimer clock; clock.start();
            for (qsizetype offset=0;offset<pcm.size();offset+=1280) {
                Check(voice.feedPcm(pcm.mid(offset,1280)),"dependent PCM overflow");
                QTest::qWait(static_cast<int>(std::max<qint64>(1,std::min(pcm.size(),offset+1280)/32-clock.elapsed())));
                Check(tabs.count()==expectedCount && !control->historyCopyPending() &&
                      !control->openedReplayLoading() && replies.isEmpty(),"unreleased audio committed either action");
            }
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "speech release did not produce bounded recognition outcome");
            const auto words=proposed.isEmpty()?QString():proposed.first().at(0).toString();
            const auto score=proposed.isEmpty()?0.:proposed.first().at(1).toDouble();
            std::cout << "History sequence PCM " << name << ": " << words.toStdString() << " (" << score << ")\n" << std::flush;
        };
        for (const auto *bad:{"cancelled","thirdAction"}) {
            feed(bad,baseCount);
            Check(tabs.count()==baseCount && replies.isEmpty() && !control->historyCopyPending(),
                  "unsupported follow-up or correction was reduced to a standalone copy");
        }
        auto altered=[&](int count,bool cancelMove) {
            Check(Until([&]{return tabs.count()==count+1 && tabs.current()!=a12 &&
                trail->property("action").toString()=="viewer.seek" && trail->property("active").toBool();},15000),
                "new preview never led to its actual timeline guide");
            auto *const tab=tabs.current();
            auto &view=*tab->viewer();
            const auto initialTime=view.timeMs();
            Check(initialTime!=6380 && a12View.timeMs()==1230,"source or copy moved before the timeline cue");
            if (cancelMove) QTest::keyClick(window,Qt::Key_Escape);
            else view.refreshInputPreview();  // same saved script, different native preview generation
            Check(Until([&]{return Status(bar->property("outcome").toMap())=="changed" &&
                          !trail->property("active").toBool();},3000) &&
                  tabs.count()==count+1 && tabs.current()==tab && tab->tas()->baseScript()==expected &&
                  view.timeMs()==initialTime && a12View.timeMs()==1230,
                  "post-open cancellation or preview ABA moved/closed a tab");
        };
        choose(a12,good);
        int start=tabs.count();
        feed("first",start);
        altered(start,true);
        choose(a12,good);
        start=tabs.count();
        feed("copyFirst",start);
        altered(start,false);

        for (const auto *name:{"first","copyFirst"}) {
            choose(a12,good);
            start=tabs.count();
            feed(name,start);
            Check(Until([&]{return Status(bar->property("outcome").toMap())=="ok" &&
                bar->property("outcome").toMap().value("data").toMap().value("navigation_done").toBool();},18000),
                "positive dependent Voice did not report the actual checkpoint");
            auto *const tab=tabs.current();
            QStringList effects;
            for (const auto &step:afterTrail) effects<<step.at(0).toString();
            const auto seek=effects.indexOf(QStringLiteral("apply:viewer.seek"));
            const auto open=effects.indexOf(QStringLiteral("history-preflight"));
            Check(open>=0 && seek>open && effects.last()=="native-commit" &&
                  tabs.count()==start+1 && tab!=a12 && tab->viewer()->timeMs()==6380 &&
                  tab->viewer()->localSettledInputPreviewSerial(expected) &&
                  tab->tas()->origin().value("session")==good && !tab->controller()->running() &&
                  a12View.timeMs()==1230 && a12Source.baseInputScript()==donor &&
                  a12->tas()->baseRevision()==sourceRev && a12->setup()->values()==sourceSetup,
                  "copy, settled result identity, cursor order or source invariants were not exact");
            std::cout << "History sequence native: new tab’s checkpoint 6380 ms; source 1230 ms; "
                      << effects.join(", ").toStdString() << "\n";
        }

        // Leaving the new tab while its saved preview is loading
        // protects both playheads and does not undo the already-made copy.
        choose(a12,good);
        replies.clear();
        start=tabs.count();
        Check(Status(Send(*control,command))=="accepted" &&
              Until([&]{return control->openedReplayLoading() && tabs.count()==start+1 && tabs.current()!=a12;},12000),
              "the waiting new-tab dependency could not be observed");
        auto *const left=tabs.current();
        const auto initial=left->viewer()->timeMs();
        tabs.setCurrentIndex(tabs.indexOf(a12->id()));
        Check(Until([&]{return !replies.isEmpty() && Status(replies.last().at(0).toMap())=="changed";},3000) &&
              tabs.count()==start+1 && tabs.current()==a12 && left->viewer()->timeMs()==initial &&
              left->tas()->baseScript()==expected && a12View.timeMs()==1230,
              "leaving the result tab retargeted the pending move or discarded the copy");

        // Real named rows with no pickup never clamp to a random mark/finish.
        choose(a12,noPickup);
        replies.clear();
        start=tabs.count();
        Check(Status(Send(*control,command))=="accepted" &&
              Until([&]{return !replies.isEmpty() && Status(replies.last().at(0).toMap())=="changed";},18000)
              && tabs.count()==start+1 && tabs.current()->viewer()->timeMs()==0 && a12View.timeMs()==1230 &&
              replies.last().at(0).toMap().value("data").toMap().value("preview_ready").toBool() &&
              tabs.current()->viewer()->localSettledInputPreviewSerial(tabs.current()->tas()->baseScript()) &&
              !tabs.current()->viewer()->localCheckpointTime(0,false),
              "no-checkpoint actual result caused a blind seek or rolled back its genuine copy");

        choose(a12,good);
        replies.clear();
        start=tabs.count();
        Check(QMetaObject::invokeMethod(popup,"open") &&
              Until([&]{return !popup->property("ticket").toString().isEmpty();}),
              "typed palette didn't open on the real History row");
        auto *const field=window->activeFocusItem();
        Check(field && field->objectName()=="localCommandField" && field->setProperty("text",command) &&
              QMetaObject::invokeMethod(popup,"send") &&
              Until([&]{return !replies.isEmpty() &&
                  replies.last().at(0).toMap().value("data").toMap().value("navigation_done").toBool();},18000) &&
              tabs.count()==start+1 && tabs.current()->viewer()->timeMs()==6380 && a12View.timeMs()==1230 &&
              !popup->property("visible").toBool(),"typed palette did not open then seek on the exact new tab");

        // A different installed stock race gives the true multiple-pickup
        // contrast. This is native frame data, not a stand-in A12 clock.
        const auto install=QDir(QFileInfo(packs).canonicalFilePath());
        const auto multiReplay=QDir::cleanPath(install.absoluteFilePath(
            "../GameData/Tracks/Campaigns/Nations/Blue/C02-Race.Replay.gbx"));
        QVariantMap plan;
        QString openError;
        bool planned=false;
        tabs.planFileOpen(multiReplay,[&](const QVariantMap &verified,const QString &error) {
            plan=verified;openError=error;planned=true;
        },false);
        const bool gotPlan=Until([&]{return planned;},12000);
        if (!gotPlan || !openError.isEmpty())
            std::cout << "History sequence native: C02 file plan: " << openError.toStdString() << "\n";
        Check(gotPlan && openError.isEmpty(),"installed multi-pickup fixture unavailable");
        auto *const multi=tabs.tabAt(tabs.openPreparedNewTab(plan));
        Check(multi && multi!=a12,"installed multi-pickup fixture could not open separately");
        multi->controller()->setPreviewExtentMs(QStringLiteral("45000"));
        Check(tabs.saveSetupToTas(tabs.indexOf(multi->id())),"couldn't pin the native fixture's preview length");
        const auto multiScript=multi->tas()->baseScript();
        Check(Until([&]{return multi->viewer()->localSettledInputPreviewSerial(multiScript).has_value();},18000),
              "multi-pickup input preview did not settle");
        int last=0;
        int n=0;
        for (const auto &event:multi->viewer()->localReplayEventSnapshot().splits)
            if (!event.isFinish) { ++n;last=std::max(last,static_cast<int>(event.timeMs)); }
        Check(n>1 && last<44500,"the native comparison for ambiguity needs at least two reached pickups");
        const auto multiSaved=save(*multi,multiScript,45000,last+100);
        choose(multi,multiSaved);
        replies.clear();
        start=tabs.count();
        Check(Status(Send(*control,QStringLiteral("open the selected history result in a new tab then go to its checkpoint")))=="accepted" &&
              Until([&]{return !replies.isEmpty() && Status(replies.last().at(0).toMap())=="clarify";},24000) &&
              tabs.count()==start+1 && tabs.current()!=multi && tabs.current()->viewer()->timeMs()==0,
              "an ambiguous actual copied run moved without asking which checkpoint");
        auto *const openedMulti=tabs.current();
        const auto choices=replies.last().at(0).toMap().value("data").toMap().value("choices").toList();
        Check(choices.size()>1,"clarification contained no actual pickup choices");
        const auto first=choices.first().toMap().value("time_ms").toLongLong();
        Check(Status(Send(*control,QStringLiteral("first one")))=="ok" &&
              tabs.current()==openedMulti && openedMulti->viewer()->timeMs()==first &&
              tabs.count()==start+1 && multi->viewer()->timeMs()==1230,
              "clarified pickup did not stay bound to the exact newly opened result");
        const auto secondPickup=choices.at(1).toMap().value("time_ms").toLongLong();
        Check(secondPickup>first && Status(Send(*control,QStringLiteral("go to the second checkpoint")))=="ok" &&
              tabs.current()==openedMulti && openedMulti->viewer()->timeMs()==secondPickup &&
              multi->viewer()->timeMs()==1230 && tabs.count()==start+1,
              "chronological pickup did not seek on the copied C02 replay alone");
        std::cout << "History sequence native: second actual C02 pickup " << secondPickup
                  << " ms; source 1230 ms unchanged.\n";
        // The extra utterance is optional so the original History suite
        // can still run unchanged against its pinned audio directory.
        if (QFileInfo::exists(QDir(samples).filePath("ordinalThird.pcm"))) {
            Check(choices.size()>2,"a third pickup is required for the spoken occurrence proof");
            const auto thirdPickup=choices.at(2).toMap().value("time_ms").toLongLong();
            feed("ordinalThird",start+1);
            Check(thirdPickup>secondPickup && Until([&]{
                return openedMulti->viewer()->timeMs()==thirdPickup && !trail->property("active").toBool();
            },4000) && tabs.current()==openedMulti && multi->viewer()->timeMs()==1230 &&
                tabs.count()==start+1 && !openedMulti->controller()->running(),
                "spoken third pickup did not seek on the copied run alone");
            std::cout << "History sequence native: spoken third C02 pickup " << thirdPickup << " ms.\n";
        }
        std::cout << "History sequence native: clarified " << choices.size()
                  << " actual C02 choices without moving the source.\n";
    });
}

void CheckA12HistoryCopy(const QString &packs, const QString &model, const QString &samples) {
    using namespace forevertas;
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &guide=GuidedRun::Instance();
        guide.attach(nullptr,fixture.object(),nullptr);
        guide.start();
        Check(Until([&]{return !guide.opening();}) && guide.active() && guide.problem().isEmpty(),
              "stock A12 fixture was not opened");
        auto *const sourceTab=fixture.tabs().current();
        auto *const sourceTas=sourceTab->tas();
        auto &source=*sourceTab->controller();
        auto &sourceView=*sourceTab->viewer();
        Check(Until([&]{return sourceView.loaded() && !sourceView.loading() &&
            sourceView.localCheckpointTime(0,false)==6380 && fixture.tabs().history()->mapKey()==sourceTas->mapKey();}),
            "stock A12 selected run is unavailable");
        guide.close();
        sourceView.pause();
        const auto sourceSetup=source.setup()->values();
        const auto sourceScript=source.baseInputScript();
        const auto sourceRev=sourceTas->baseRevision();
        const auto sourceJob=source.searchSerial();

        // An actual finite native search on the existing A12 map, in this
        // isolated test HOME. Different inputs prove no fallback to the
        // selected tab's current base. Never run or time somebody's live job.
        SearchRequest request{packs.toStdString(),source.replayPath().toStdString()};
        request.backend=PhysicsBackend::OptimizedCpu;
        request.validationSeed=source.validationSeed();
        request.simulationHorizonMs=20000;
        const auto donor=ParseInputScript("0.00 press up\n0.50 press left\n0.90 rel left\n");
        Check(bool(donor),"invalid scratch search inputs");
        request.baseInputCommands=donor.commands;
        request.modifiers.front().settings["minTimeMs"]="500";
        request.modifiers.front().settings["maxTimeMs"]="6380";
        auto target=FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings;
        target["minTimeMs"]="0";
        target["maxTimeMs"]="20000";
        target["mode"]="total";
        request.evaluationTarget={kVelocityEvaluationId,target};
        SearchRunControl bound;
        bound.iterationLimit=12;
        bound.sampleBestTimeline=false;
        const auto result=RunSearch(request,&bound);
        Check(result.iterations==12 && !result.bestInputs.empty() && std::isfinite(result.bestScore),
              "no genuinely completed native CPU result for History fixture");
        SearchTags tags;
        tags.tasId=sourceTas->id(); tags.tasName=sourceTas->name(); tags.tabId=sourceTab->id();
        tags.tabName=sourceTab->name(); tags.searchId=1; tags.mapKey=sourceTas->mapKey(); tags.mapName=sourceTas->mapName();
        const auto session=SearchSessionStore::Create(request,tags);
        SearchSessionStore::SaveCycle(session,request,1,result,sourceRev);
        SearchSessionStore::SaveCycle(session,request,2,result,sourceRev);
        SearchLiveUpdate cancelledResult;
        cancelledResult.winnerSource=result.winnerSource;
        cancelledResult.bestInputs=result.bestInputs;
        cancelledResult.bestScore=result.bestScore;
        cancelledResult.bestEvaluationTimeMs=result.bestEvaluationTimeMs;
        cancelledResult.iterations=result.iterations;
        SearchSessionStore::SaveAbortedCycle(session,request,3,cancelledResult,sourceRev);
        const auto savedRow=SearchSessionStore::Cycle(session.directory,1);
        const auto expected=SearchSessionStore::Inputs(session.directory,savedRow.value("inputFile").toString());
        Check(!expected.isEmpty() && expected!=sourceScript && !savedRow.value("aborted").toBool(),
              "fixture accidentally used the active base or unsaved result");

        auto *panel=FindVisual(window->contentItem(),"historyPanel");
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *backend=qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *history=fixture.tabs().history();
        Check(panel && bar && backend && history && QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && bar->property("runOnRelease").toBool();}),
              "ordinary local History voice path unavailable");
        auto *const dock=FindVisual(window->contentItem(),"dockSpace");
        auto *const newTasButton=FindVisual(panel,"historyNewTasButton");
        Check(dock && newTasButton && QMetaObject::invokeMethod(dock,"setOpen",
              Q_ARG(QVariant,QVariant("history")),Q_ARG(QVariant,QVariant(true))),
              "cannot reveal the real native History dock as a user would");
        Check(Until([&]{
            QVariant shown;
            return QMetaObject::invokeMethod(dock,"selectShownPanel",Q_RETURN_ARG(QVariant,shown),
                                    Q_ARG(QVariant,QVariant("history"))) && shown.toBool() && panel->isVisible();
        }),"History dock did not expose a real visible control");
        OpenHistoryGroup(history, panel, session.directory);
        Check(Until([&]{return history->indexOf(session.directory,3)>=0;}),
              "the actual native History table did not contain the saved rows");
        const auto phrase=QStringLiteral("open the selected history result in a new tab");
        const auto oldCount=fixture.tabs().count();
        QSignalSpy finished(backend,&LocalControl::historyCopyFinished);
        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        auto choose=[&](int restart,bool preview) {
            const int index=history->indexOf(session.directory,restart);
            Check(index>=0 && QMetaObject::invokeMethod(panel,"choose",Q_ARG(QVariant,QVariant(index)),
                                                       Q_ARG(QVariant,QVariant(preview))),
                  "actual History row could not be chosen");
            Check(source.selectedCycleRestart()==restart && source.selectedSessionDirectory()==session.directory,
                  "native History controller did not select the same row");
            if (preview)
                Check(Until([&]{return sourceView.previewInputScript()==source.selectedInputsText() &&
                    sourceView.selectedRunId()=="preview" && sourceView.tickCount()>1 && !sourceView.loading();}),
                    "selected History preview did not settle");
        };
        // Explicit selection in the display is necessary even if controller
        // has already followed a saved row as its automatic current entry.
        Check(source.selectHistoryRow(session.directory,1),"cannot establish controller-only row selection");
        Check(Status(backend->stageSpeech(backend->begin(),phrase,1))=="blocked" &&
              fixture.tabs().count()==oldCount,"controller-followed row copied without explicit UI selection");
        choose(3,false);
        Check(Status(backend->stageSpeech(backend->begin(),phrase,1))=="blocked" &&
              fixture.tabs().count()==oldCount,"aborted local row became an openable copy");
        choose(1,true);
        const auto prepared=backend->stageSpeech(backend->begin(),phrase,1);
        Check(Status(prepared)=="prepared","explicit completed Qt row failed to prepare");
        choose(2,false);
        Check(Status(backend->finishGuided(Ticket(prepared)))=="stale" && fixture.tabs().count()==oldCount,
              "an in-flight command copied a replacement selection");
        choose(1,true);
        const auto checking=Send(*backend,phrase);
        Check(Status(checking)=="accepted" && backend->historyCopyPending(),
              "copy did not stage native asynchronous map preflight");
        backend->cancel();
        Check(!backend->historyCopyPending() && fixture.tabs().count()==oldCount,
              "cancellation didn't revoke the result-copy preparation");

        const auto savedInput=QDir(session.directory).filePath(savedRow.value("inputFile").toString());
        const auto movedInput=savedInput+QStringLiteral(".own-history-copy-test");
        Check(QFile::rename(savedInput,movedInput),"couldn't temporarily move our fixture's own saved inputs");
        const auto gone=Send(*backend,phrase);
        const bool restored=QFile::rename(movedInput,savedInput);
        Check(restored && Status(gone)=="blocked" && fixture.tabs().count()==oldCount && !backend->historyCopyPending(),
              "missing saved inputs were used or their fixture could not be restored");

        auto feed=[&](const char *name,int expectedCount) {
            QFile file(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(file.open(QFile::ReadOnly),"offline History sample missing");
            const auto body=file.readAll();
            const auto before=sourceView.localReplayEventSnapshot().identity;
            const auto selectionRev=panel->property("voiceResultRevision").toInt();
            proposed.clear(); failed.clear();
            Check(body.size()>32000 && body.size()%2==0 && voice.beginStream(),"couldn't start local offline result stream");
            QElapsedTimer pace; pace.start();
            for (qsizetype offset=0;offset<body.size();offset+=1280) {
                Check(voice.feedPcm(body.mid(offset,1280)),"History PCM overflow");
                const auto deadline=std::min(body.size(),offset+1280)/32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1,deadline-pace.elapsed())));
                Check(fixture.tabs().count()==expectedCount && !backend->historyCopyPending() && finished.isEmpty(),
                      "unreleased audio copied or scheduled a result");
            }
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "History command had no bounded recognition outcome");
            const auto text=proposed.isEmpty()? QString() : proposed.first().at(0).toString();
            const auto score=proposed.isEmpty()?0.:proposed.first().at(1).toDouble();
            const auto after=sourceView.localReplayEventSnapshot().identity;
            std::cout << "History PCM " << name << ": " << text.toStdString() << " (" << score << ")"
                      << "; selected " << before.runId.toStdString() << "/" << before.loadSerial << "/" << before.runRevision
                      << " -> " << after.runId.toStdString() << "/" << after.loadSerial << "/" << after.runRevision
                      << "; row generation " << selectionRev << " -> " << panel->property("voiceResultRevision").toInt()
                      << "\n" << std::flush;
        };
        for (const auto *bad : {"cancelled","bestNotSelected"}) {
            finished.clear();
            feed(bad,oldCount);
            Check(finished.isEmpty() && !backend->historyCopyPending() && fixture.tabs().count()==oldCount,
                  "unsupported/corrected History utterance copied a row");
        }
        // Escape while the actual guided menu is shown must neither
        // open a copy nor leave a menu which looks like pending work.
        auto *const menu=panel->findChild<QObject *>("historyRowMenu");
        Check(menu && !menu->property("visible").toBool(),"unexpected manual History context menu");
        choose(1,true);
        finished.clear();
        feed("selected",oldCount);
        Check(Until([&]{return menu->property("opened").toBool() && trail->property("active").toBool();}),
              "no real History context menu appeared before the copy");
        QTest::keyClick(window,Qt::Key_Escape);
        Check(Until([&]{return !menu->property("visible").toBool() && !trail->property("active").toBool();}) &&
              !backend->historyCopyPending() && fixture.tabs().count()==oldCount && finished.isEmpty(),
              "Escape left the guided History menu or made a copy");

        QStringList newIds;
        for (const char *name : {"selected","copy"}) {
            const auto prev=fixture.tabs().count();
            if (fixture.tabs().current()!=sourceTab)
                fixture.tabs().setCurrentIndex(fixture.tabs().indexOf(sourceTab->id()));
            choose(newIds.isEmpty()?1:2,true);
            beforeTrail.clear(); afterTrail.clear(); finished.clear();
            QVariant rect, able, shown;
            QMetaObject::invokeMethod(trail,"liveRect",Q_RETURN_ARG(QVariant,rect),
                                     Q_ARG(QVariant,QVariant::fromValue(static_cast<QObject *>(newTasButton))));
            QMetaObject::invokeMethod(dock,"canUsePanel",Q_RETURN_ARG(QVariant,able),Q_ARG(QVariant,QVariant("history")));
            QMetaObject::invokeMethod(dock,"showingPanel",Q_RETURN_ARG(QVariant,shown),Q_ARG(QVariant,QVariant("history")));
            for (auto *item=newTasButton;item!=nullptr;item=item->parentItem()) {
                const auto point=item->mapToScene(QPointF());
                std::cout << "History geometry " << item->objectName().toStdString() << ": "
                          << point.x() << "," << point.y() << " " << item->width() << "x" << item->height()
                          << " visible " << item->isVisible() << " clip " << item->clip() << "\n";
            }
            std::cout << "History geometry ready " << able.toBool() << "/" << shown.toBool()
                      << "; clipped " << rect.toRectF().width() << "x" << rect.toRectF().height()
                      << "; active " << window->isActive() << ", mode " << trail->property("mode").toInt() << '\n' << std::flush;
            feed(name,prev);
            const auto terminal=[&]{
                if (!finished.isEmpty() && Status(finished.last().at(0).toMap())!="accepted") return true;
                const auto ui=bar->property("outcome").toMap();
                return Status(ui)=="blocked" || Status(ui)=="cancelled" || Status(ui)=="stale" ||
                    Status(ui)=="proposal" || Status(ui)=="invalid";
            };
            const bool ready=Until(terminal,34000) && !finished.isEmpty() &&
                finished.last().at(0).toMap().value("data").toMap().value("preview_ready").toBool();
            auto *const opened=fixture.tabs().current();
            const auto receipt=finished.isEmpty()?QVariantMap{}:finished.last().at(0).toMap();
            std::cout << "History copy " << name << ": " << ready << ", tabs " << fixture.tabs().count()
                      << ", receipt " << receipt.value("brief").toString().toStdString()
                      << ", detail " << receipt.value("message").toString().toStdString()
                      << ", UI " << bar->property("reply").toString().toStdString()
                      << ", cues " << beforeTrail.size() << "/" << afterTrail.size() << '\n' << std::flush;
            Check(ready && fixture.tabs().count()==prev+1 && opened && opened!=sourceTab &&
                  opened->tas()!=sourceTas && opened->tas()->baseScript()==expected &&
                  opened->viewer()->previewInputScript()==expected && opened->viewer()->selectedRunId()=="preview" &&
                  opened->viewer()->loadedMapKey()==sourceTas->mapKey() &&
                  !opened->controller()->running() && source.baseInputScript()==sourceScript &&
                  sourceTas->baseRevision()==sourceRev && source.setup()->values()==sourceSetup &&
                  source.searchSerial()==sourceJob && !popup->property("visible").toBool(),
                  "actual new tab preview didn't hold exact data or the source was changed");
            const auto origin=opened->tas()->origin();
            Check(origin.value("session")==session.directory && origin.value("restart")==newIds.size()+1,
                  "actual copy lineage targeted a different saved result");
            Check(!newIds.contains(opened->tas()->id()),"copy replaced or reused a prior TAS");
            newIds<<opened->tas()->id();
            const auto cue=std::find_if(afterTrail.cbegin(),afterTrail.cend(),[](const auto &step) {
                return step.at(0).toString()=="review:history.open_copy" || step.at(0).toString()=="apply:history.open_copy";
            });
            const auto preflight=std::find_if(afterTrail.cbegin(),afterTrail.cend(),[](const auto &step) {
                return step.at(0).toString()=="history-preflight";
            });
            Check(cue!=afterTrail.cend() && std::find(beforeTrail.cbegin(),beforeTrail.cend(),*cue)!=beforeTrail.cend()
                  && cue<preflight && preflight!=afterTrail.cend() && cue->at(2).toInt()>0,
                  "actual New TAS control did not paint before native preflight");
            if (rect.toRectF().width()<4) {
                const auto menu=std::find_if(afterTrail.cbegin(),afterTrail.cend(),[](const auto &step) {
                    return step.at(0).toString()=="open-history-result-menu";
                });
                Check(menu<cue && menu->at(2).toInt()<cue->at(2).toInt(),
                      "the clipped footer did not use the actual row menu before the native menu item");
            }
        }
        fixture.tabs().setCurrentIndex(fixture.tabs().indexOf(sourceTab->id()));
        choose(1,true);
        finished.clear();
        Check(QMetaObject::invokeMethod(popup,"open") && Until([&]{return popup->property("ticket").toString().size()>0;}),
              "ordinary typed palette did not open a current local request");
        auto *const text=window->activeFocusItem();
        Check(text && text->objectName()=="localCommandField" && text->setProperty("text",QStringLiteral("open the selected saved result in a new tab")) &&
              QMetaObject::invokeMethod(popup,"send"),"typed palette cannot submit the selected result");
        Check(Until([&]{return !finished.isEmpty() &&
              finished.last().at(0).toMap().value("data").toMap().value("preview_ready").toBool();},33000)
              && fixture.tabs().count()==oldCount+3 && fixture.tabs().current()!=sourceTab &&
              fixture.tabs().current()->tas()->baseScript()==expected &&
              source.baseInputScript()==sourceScript && source.setup()->values()==sourceSetup &&
              !popup->property("visible").toBool(),
              "typed palette dispatch did not give the same exact, non-destructive native preview");
        fixture.tabs().library().flush();
        Check(QFileInfo::exists(fixture.tabs().library().directory(sourceTas)+"/tas.json") &&
              SearchSessionStore::Cycle(session.directory,1)==savedRow,
              "existing TAS or original verified result didn't survive the separate copies");
        std::cout << "A12 History: completed native CPU fixture, actual selected Qt row, exact new-tab previews and unchanged source.\n";
    });
}

void CheckA12WindowSequence(const QString &packs, const QString &model, const QString &samples) {
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *trail,Fixture &fixture) {
        auto &guide=GuidedRun::Instance();
        guide.attach(nullptr,fixture.object(),nullptr);
        guide.start();
        Check(Until([&]{return !guide.opening();}) && guide.active() && guide.problem().isEmpty(),
              "A12 guide was not open");
        auto &search=fixture.controller();
        auto &viewer=fixture.viewer();
        Check(Until([&]{return viewer.loaded() && !viewer.loading() && viewer.localCheckpointTime(0,false)==6380;}) &&
              search.tas()->mapName().contains("A12-Speed") && search.modifierPasses().size()==3,
              "native selected A12 checkpoint and passes not loaded");
        guide.close();
        viewer.pause();
        viewer.setCurrentTick(8);
        search.setModifierPassEnabled(1,false);
        search.setWindowChain("pass:1","orange",true);
        for (const int index : {0,2}) {
            search.setModifierPassSetting(index,"minTimeMs","100");
            search.setModifierPassSetting(index,"maxTimeMs","300");
            search.setModifierPassSetting(index,"maxTimeMode","fixed");
        }
        const auto before=search.modifierPasses();
        const auto settings=search.setup()->values();
        const auto inputs=search.baseInputScript();
        const auto target=search.evaluationTargetSettings();
        const auto strategy=search.searchAlgorithmSettings();
        const auto serial=search.searchSerial();
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *history=window->findChild<EditHistory *>("editHistory");
        auto *selector=FindVisual(window->contentItem(),"modifierPassSelector");
        Check(bar && history && selector && QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && bar->property("runOnRelease").toBool();}),
              "ordinary local Voice mode did not prepare");
        history->reset();
        QSignalSpy beforeTrail(trail,SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail,SIGNAL(observed(QString,int,int)));
        QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
        QSignalSpy proposed(&voice,&LocalVoice::proposed), failed(&voice,&LocalVoice::failed);
        QStringList actualOrder;
        bool afterTimeline=false;
        QObject observer;
        QObject::connect(&search,&SearchController::modifierPassesChanged,&observer,[&]{
            actualOrder << "write";
            afterTimeline = std::any_of(afterTrail.cbegin(),afterTrail.cend(),[](const auto &step) {
                return step.at(0).toString()=="window-navigation";
            });
        });
        QObject::connect(&viewer,&forevertas::viewer::RaceViewerController::timeChanged,&observer,[&]{
            actualOrder << "seek";
        });
        auto noOtherChanges=[&] {
            return search.baseInputScript()==inputs && search.evaluationTargetSettings()==target &&
                   search.searchAlgorithmSettings()==strategy && search.searchSerial()==serial &&
                   !search.running() && !popup->property("visible").toBool() &&
                   !bar->property("pendingReview").toBool();
        };
        auto feed=[&](const char *name) {
            QFile pcm(QDir(samples).filePath(QString::fromLatin1(name)+".pcm"));
            Check(pcm.open(QFile::ReadOnly),"sequence speech missing");
            const auto body=pcm.readAll();
            proposed.clear(); failed.clear();
            Check(body.size()>32000 && body.size()%2==0 && voice.beginStream(),"couldn't begin local sequence audio");
            QElapsedTimer pace; pace.start();
            for (qsizetype i=0;i<body.size();i+=1280) {
                Check(voice.feedPcm(body.mid(i,1280)),"sequence stream overflow");
                const auto deadline=std::min(body.size(),i+1280)/32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1,deadline-pace.elapsed())));
                Check(actualOrder.isEmpty() && writes.isEmpty() && viewer.timeMs()==80 &&
                      search.setup()->values()==settings && noOtherChanges(), "unreleased audio acted on either dependency");
            }
            voice.finish();
            Check(Until([&]{return proposed.size()+failed.size()==1 && !voice.finishing();},6000),
                  "sequence audio did not get one release reaction");
            const auto result=proposed.isEmpty()? QString() : proposed.first().at(0).toString();
            const auto score=proposed.isEmpty()?0.:proposed.first().at(1).toDouble();
            std::cout << "A12 sequence " << name << ": " << result.toStdString() << " (" << score << ")";
            if (!failed.isEmpty()) std::cout << "; rejected " << failed.first().at(0).toString().toStdString();
            std::cout << '\n' << std::flush;
        };
        for (const char *s : {"cancelled","unknownSeek"}) {
            feed(s);
            Check(!trail->property("active").toBool() && viewer.timeMs()==80 &&
                  search.setup()->values()==settings && actualOrder.isEmpty() && writes.isEmpty(),
                  "rejected tail executed the standalone prefix");
        }
        for (const char *s : {"allEnd","scopedStart"}) {
            const bool scoped=QString::fromLatin1(s)=="scopedStart";
            const QString min=scoped?"5880":"500";
            const qint64 destination=scoped?5880:6380;
            const QList<int> indices=scoped?QList<int>{2}:QList<int>{0,2};
            auto expected=before;
            for (const int index : indices) {
                auto row=expected[index].toMap();
                auto values=row.value("settings").toMap();
                values.insert("minTimeMs",min);
                values.insert("maxTimeMs","6380");
                row.insert("settings",values); expected[index]=row;
            }
            actualOrder.clear(); beforeTrail.clear(); afterTrail.clear(); writes.clear(); afterTimeline=false;
            feed(s);
            const bool settled=Until([&]{ return search.modifierPasses()==expected && viewer.timeMs()==destination; },8000);
            std::cout << "Native sequence outcome " << s << ": " << settled << ", writes " << writes.size()
                      << ", playhead " << viewer.timeMs() << ", effects " << actualOrder.join(",").toStdString()
                      << ", reply " << bar->property("reply").toString().toStdString() << '\n' << std::flush;
            Check(settled && actualOrder==QStringList{"write","seek"} && afterTimeline && writes.size()==1 &&
                  noOtherChanges() && history->canUndo(), "two visible native actions did not occur in committed order");
            QStringList expectedTrace;
            for (const int i : indices) {
                const auto n=QString::number(i+1);
                expectedTrace << "open-pass-dropdown:"+n << "select-pass:"+n << "pass-window-pair:"+n;
            }
            expectedTrace << "window-navigation:0" << "native-commit:0";
            int frame=0;
            QStringList seen;
            for (const auto &step : afterTrail) {
                const auto key=step.at(0).toString();
                if (key.startsWith("panel:")) continue;
                const auto nextFrame=step.at(2).toInt();
                Check((nextFrame>frame || (nextFrame==frame && key=="native-commit")) &&
                      std::find(beforeTrail.cbegin(),beforeTrail.cend(),step)!=beforeTrail.cend(),
                      "a real native widget acted ahead of its cursor");
                frame=nextFrame;
                seen << key+":"+QString::number(step.at(1).toInt());
            }
            Check(seen==expectedTrace && bar->property("showUndo").toBool(),
                  "window selection/navigation cursor story or one-edit Undo was lost");
            actualOrder.clear(); writes.clear();
            Check(QMetaObject::invokeMethod(bar,"undo") &&
                  Until([&]{return search.modifierPasses()==before;},7500) && search.setup()->values()==settings &&
                  actualOrder==QStringList{"write"} && writes.size()==1 && !history->canUndo() &&
                  viewer.timeMs()==destination && noOtherChanges(), "one Undo changed the timeline or left settings behind");
            viewer.setCurrentTick(8);
        }
        std::cout << "A12 two-action audio: actual pass rows and timeline, write then seek, one settings-only Undo, unsupported/corrected tail inert.\n";
    });
}

void CheckA12PassWindows(const QString &packs, const QString &model, const QString &samples) {
    AppPreferences::Instance().setPacksDirectory(packs);
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto &guide = GuidedRun::Instance();
        guide.attach(nullptr, fixture.object(), nullptr);
        guide.start();
        Check(Until([&] { return !guide.opening(); }) && guide.active() && guide.problem().isEmpty(),
              "stock A12 guide does not open");
        auto &search = fixture.controller();
        auto &viewer = fixture.viewer();
        Check(Until([&] { return viewer.loaded() && !viewer.loading() &&
            viewer.tickCount() >= 1900 && viewer.localCheckpointTime(0, false) == 6380; }),
            "missing actual stock A12 time reference");
        guide.close();
        viewer.pause();
        viewer.setCurrentTick(8);
        const auto startingClock = viewer.timeMs();
        const auto base = search.baseInputScript();
        const auto target = search.evaluationTargetSettings();
        const auto targetId = search.evaluationTargetId();
        const auto config = search.searchAlgorithmSettings();
        const auto serial = search.searchSerial();
        Check(search.tas()->mapName().contains("A12-Speed") && search.modifierPasses().size() == 3,
              "fixture did not load the guided A12 passes");
        // A disabled, separately chained pass must keep its complete row
        // metadata even after enabled-pass commit and native EditHistory Undo.
        search.setModifierPassEnabled(1, false);
        search.setWindowChain("pass:1", "orange", true);
        for (const int index : {0, 2}) {
            search.setModifierPassSetting(index, "minTimeMs", "100");
            search.setModifierPassSetting(index, "maxTimeMs", "300");
            search.setModifierPassSetting(index, "maxTimeMode", "fixed");
        }
        const auto before = search.modifierPasses();
        const auto beforeSetup = search.setup()->values();
        auto *bar = FindVisual(window->contentItem(), "localVoiceControl");
        auto *composition = FindVisual(window->contentItem(), "modifierComposition");
        auto *selector = FindVisual(window->contentItem(), "modifierPassSelector");
        auto *backend = qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        auto *history = window->findChild<EditHistory *>("editHistory");
        Check(bar && composition && selector && backend && history, "A12 real window controls absent");
        auto *dropdown = selector->property("popup").value<QObject *>();
        Check(dropdown && QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(true))) &&
              Until([&]{ return voice.ready() && bar->property("runOnRelease").toBool(); }),
              "ordinary opt-in voice command mode failed to prepare");
        history->reset();
        QSignalSpy beforeTrail(trail, SIGNAL(aboutToAct(QString,int,int))), afterTrail(trail, SIGNAL(observed(QString,int,int)));
        QSignalSpy opens(dropdown, SIGNAL(visibleChanged())), picks(selector, SIGNAL(currentIndexChanged()));
        QSignalSpy writes(&search, &SearchController::modifierPassesChanged);
        QSignalSpy proposals(&voice,&LocalVoice::proposed), errors(&voice,&LocalVoice::failed);
        const auto guarded = [&] {
            return search.baseInputScript() == base && search.evaluationTargetId() == targetId &&
                   search.evaluationTargetSettings() == target && search.searchAlgorithmSettings() == config &&
                   search.searchSerial() == serial && !search.running() && viewer.timeMs() == startingClock &&
                   !popup->property("visible").toBool() && !bar->property("pendingReview").toBool();
        };
        auto feed = [&](const char *name) {
            QFile clip(QDir(samples).filePath(QString::fromLatin1(name) + ".pcm"));
            Check(clip.open(QFile::ReadOnly), "pass window PCM not found");
            const auto body = clip.readAll();
            proposals.clear();
            errors.clear();
            Check(body.size() > 32000 && body.size()%2 == 0 && voice.beginStream(), "offline window stream did not start");
            QElapsedTimer pace;
            pace.start();
            for (qsizetype offset=0; offset<body.size(); offset+=1280) {
                Check(voice.feedPcm(body.mid(offset,1280)), "offline window stream behind");
                const auto deadline=std::min(body.size(),offset+1280)/32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1,deadline-pace.elapsed())));
                Check(writes.isEmpty() && guarded(), "audio prefix wrote a setup or moved the playhead");
            }
            voice.finish();
            Check(Until([&]{ return proposals.size()+errors.size()==1 && !voice.finishing(); },6000),
                  "offline window voice did not reach one final outcome");
            const auto text=proposals.isEmpty() ? QString() : proposals.at(0).at(0).toString();
            const auto confidence=proposals.isEmpty() ? 0. : proposals.at(0).at(1).toDouble();
            std::cout << "A12 Window " << name << ": " << text.toStdString()
                      << " (score " << confidence << ")";
            if (!errors.isEmpty()) std::cout << "; rejected: " << errors.first().at(0).toString().toStdString();
            std::cout << "\n" << std::flush;
        };
        for (const auto *name : {"negated", "corrected", "invalidPrevious", "scopedCancel", "scopedDescriptive"}) {
            if (qEnvironmentVariableIsSet("FOREVERTAS_WINDOW_PROBE_ONE")) continue;
            feed(name);
            Check(!trail->property("active").toBool() && writes.isEmpty() &&
                  search.setup()->values() == beforeSetup && guarded(), "unsafe window clip was executable");
        }
        for (const auto *name : {"clear", "natural", "units", "scoped", "scopedModifier"}) {
            const auto variation = QString::fromLatin1(name);
            const bool spared = variation == "scoped";
            const QString min = spared ? QStringLiteral("5880") :
                variation == "scopedModifier" ? QStringLiteral("6370") : QStringLiteral("500");
            const QList<int> indices = spared ? QList<int>{2} : QList<int>{0, 2};
            auto expected = before;
            int expectedMask = 0;
            for (const int index : indices) {
                expectedMask |= 1 << index;
                auto row = expected[index].toMap();
                auto settings = row.value("settings").toMap();
                settings.insert("minTimeMs", min);
                settings.insert("maxTimeMs", "6380");
                row.insert("settings", settings);
                expected[index] = row;
            }
            beforeTrail.clear(); afterTrail.clear(); opens.clear(); picks.clear();
            feed(name);
            const auto settingsOf = [](QQuickItem *item) {
                const auto raw = item->property("pendingVoiceWindows");
                return raw.metaType() == QMetaType::fromType<QJSValue>() ?
                    raw.value<QJSValue>().toVariant().toMap() : raw.toMap();
            };
            int seen = 0;
            const bool finished = Until([&] {
                if (search.modifierPasses() == expected) return true;
                Check(writes.isEmpty() && guarded() && search.setup()->values() == beforeSetup,
                      "window changed disk settings before the real native guide completed");
                const auto pending = settingsOf(composition);
                Check(!pending.contains("1"), "disabled pass got a provisional window");
                if (spared) Check(!pending.contains("0"), "excluded first match received a preview");
                for (const int i : indices) {
                    const auto k = QString::number(i);
                    if (!pending.contains(k)) continue;
                    const auto data = pending.value(k).toMap();
                    Check(data.value("minTimeMs") == min && data.value("maxTimeMs") == "6380" &&
                          data.value("maxTimeMode") == "fixed", "dependent fields previewed in an invalid intermediate state");
                    seen |= 1 << i;
                }
                return false;
            },7500);
            std::cout << "A12 Window state: finished " << finished << " seen " << seen << " writes " << writes.size()
                      << " opens " << opens.size() << " picks " << picks.size() << " guarded " << guarded()
                      << " phase " << trail->property("phase").toString().toStdString()
                      << " reply " << bar->property("reply").toString().toStdString() << " trail ";
            for (const auto &step : afterTrail) std::cout << step.at(0).toString().toStdString() << ":" << step.at(1).toInt() << ";";
            std::cout << "\n" << std::flush;
            Check(finished && seen == expectedMask && writes.size() == 1 && opens.size() >= 2*indices.size() &&
                picks.size() >= indices.size()-1 && guarded(), "A12 window voice did not visit exact enabled passes and commit once");
            QStringList seenSteps;
            int previous = 0;
            auto readSteps = [&] {
                for (const auto &event : afterTrail) {
                    const auto key = event.at(0).toString();
                    if (key.startsWith("panel:")) continue;
                    const auto frame = event.at(2).toInt();
                    Check((frame > previous || (key == "native-commit" && frame == previous)) &&
                          std::find(beforeTrail.cbegin(), beforeTrail.cend(), event) != beforeTrail.cend(),
                          "actual control acted before its presented cursor");
                    previous = frame;
                    seenSteps << key + ":" + QString::number(event.at(1).toInt());
                }
            };
            QStringList expectedSteps;
            for (const auto index : indices) {
                const auto row = QString::number(index+1);
                expectedSteps << "open-pass-dropdown:"+row << "select-pass:"+row << "pass-window-pair:"+row;
            }
            expectedSteps << "native-commit:0";
            readSteps();
            Check(seenSteps == expectedSteps && history->canUndo() && backend->canUndoPassEdit(),
                  "voice touched a skipped pass or lost the single Undo gesture");
            beforeTrail.clear(); afterTrail.clear(); writes.clear(); seenSteps.clear(); previous=0;
            Check(QMetaObject::invokeMethod(bar, "undo"), "real in-window Undo not callable");
            const bool undone = Until([&] { return search.modifierPasses() == before; },7500);
            std::cout << "A12 Window Undo: restored " << undone << " writes " << writes.size()
                      << " canUndo " << history->canUndo() << " guarded " << guarded()
                      << " exact setup " << (search.setup()->values() == beforeSetup)
                      << " phase " << trail->property("phase").toString().toStdString()
                      << " reply " << bar->property("reply").toString().toStdString() << " trail ";
            for (const auto &step : afterTrail) std::cout << step.at(0).toString().toStdString() << ":" << step.at(1).toInt() << ";";
            std::cout << "\n" << std::flush;
            Check(undone && writes.size() == 1 && !history->canUndo() && guarded() &&
                  search.setup()->values() == beforeSetup, "Undo failed to restore exact pre-utterance setup in one edit");
            readSteps();
            Check(seenSteps == expectedSteps, "undo windows lost cursor-before-target ordering");
            writes.clear();
            if (qEnvironmentVariableIsSet("FOREVERTAS_WINDOW_PROBE_ONE")) break;
        }
        const auto cancel = backend->stageSpeech(backend->begin(), "set pass windows from half a second until the next checkpoint", 1);
        Check(Status(cancel) == "prepared", "cancellation needed an actual prepared window");
        bar->setProperty("prepared", Ticket(cancel));
        Check(QMetaObject::invokeMethod(bar,"publish",Q_ARG(QVariant,QVariant(cancel)),Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{
                  return trail->property("targetKey")=="select-pass" && dropdown->property("visible").toBool();
              },3500), "could not demonstrate cancellation while selector open");
        QTest::keyClick(window,Qt::Key_Escape);
        Check(Until([&]{return !trail->property("active").toBool() && !dropdown->property("visible").toBool();}) &&
              writes.isEmpty() && search.setup()->values() == beforeSetup && guarded(),
              "Escape left provisional settings or reached the worker");
        std::cout << "A12 real spoken windows: exact absolute and contextual bounds, scoped exclusion, no search/playhead/other settings changes, per-row cursor and single Undo.\n";
    });
}

void TestPassSubsetAudio(const QString &model,const QString &samples) {
    LocalVoice voice(model);
    voice.prepare();
    Check(Until([&] { return !voice.preparing(); },15000) && voice.ready(),"local model did not warm");
    Fixture fixture;
    auto &search=fixture.controller();
    LocalControl backend(fixture.tabs());
    EditHistory history;
    history.setController(&search);
    history.setViewer(&fixture.viewer());
    QCoreApplication::processEvents();
    backend.bindHistory(&history);
    const auto before=BrakeFixture(search);
    history.reset();
    QSignalSpy writes(&search,&SearchController::modifierPassesChanged);
    QSignalSpy proposals(&voice,&LocalVoice::proposed), errors(&voice,&LocalVoice::failed);
    for (const char *name:{"matched","ambiguous","negated","enabled","corrected"}) {
        QFile input(QDir(samples).filePath(QString::fromLatin1(name)+QStringLiteral(".pcm")));
        Check(input.open(QFile::ReadOnly),"missing offline synthesized test phrase");
        const auto pcm=input.readAll();
        proposals.clear();
        errors.clear();
        const auto start=backend.begin();
        Check(voice.beginStream(),"could not start offline PCM stream");
        for (qsizetype offset=0;offset<pcm.size();offset+=1280) {
            Check(voice.feedPcm(pcm.mid(offset,1280)),"offline PCM feed overflowed");
            QTest::qWait(18);
        }
        Check(search.modifierPasses()==before && writes.isEmpty(),"partial audio applied input flags");
        voice.finish();
        Check(Until([&] { return proposals.size()+errors.size()==1 && !voice.finishing(); },5000),
              "offline phrase did not receive one final decision");
        const auto text=proposals.isEmpty()?QString():proposals[0][0].toString();
        const auto confidence=proposals.isEmpty()?0.:proposals[0][1].toDouble();
        const auto response=backend.stageSpeech(start,text,confidence);
        const bool positive=QString::fromLatin1(name)=="matched";
        std::cout << "Subset PCM " << name << ": " << text.toStdString() << " (" << confidence
                  << ") -> " << Status(response).toStdString() << '\n';
        if (positive) {
            Check(Status(response)=="prepared" && search.modifierPasses()==before,"clear audio failed to prepare exact subset");
            const auto key=Ticket(response);
            Check(Status(backend.visitGuidedPass(key,4,"input-deletion"))=="staged" &&
                  Status(backend.visitGuidedPass(key,5,"existing-event-perturbation"))=="staged" &&
                  Status(backend.finishGuided(key))=="ok" && writes.size()==1 &&
                  search.modifierPasses()==WithBrakeExceptFirstOff(before),"audio route differed from typed native subset");
            Check(Status(Send(backend,QStringLiteral("undo last pass edit")))=="ok" &&
                  search.modifierPasses()==before,"audio Undo failed");
            writes.clear();
        } else {
            Check((Status(response)=="clarify" || Status(response)=="proposal" || Status(response)=="invalid" || Status(response)=="blocked") &&
                  search.modifierPasses()==before && writes.isEmpty(),"ambiguous/negative PCM became a write-capable plan");
            backend.cancel();
        }
    }
}

void CheckCurrentBestNativeSpeech(const QString &packs, const QString &model, const QString &samples) {
    using namespace forevertas;
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *notice = FindVisual(window->contentItem(), QStringLiteral("localVoiceNotice"));
        auto *label = FindVisual(window->contentItem(), QStringLiteral("localVoiceReceipt"));
        auto *control = qobject_cast<LocalControl *>(window->property("localControl").value<QObject *>());
        Check(bar && notice && label && control && !voice.ready() && !voice.beginStream(), "unexpected voice controls or device");
        AppPreferences::Instance().setPacksDirectory(packs);
        AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
        auto &guide = GuidedRun::Instance();
        guide.attach(nullptr,fixture.object(),nullptr);
        guide.start();
        Check(Until([&] { return !guide.opening(); }, 30000) && guide.active() && guide.problem().isEmpty(),
              "stock A12 guided fixture unavailable");
        auto &search = fixture.controller();
        auto &viewer = fixture.viewer();
        Check(Until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() >= 1900; }, 25000),
              "A12 viewer did not load");
        guide.close();
        viewer.pause();

        // Start one bounded search as test setup, never via the inspected
        // action. The fixture stops on its first native observation.
        search.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        search.setSearchDeviceIds(QStringLiteral("cpu"));
        search.setEvaluationTargetId(QString::fromLatin1(kVelocityEvaluationId));
        search.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20000"));
        search.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
        search.setSimulationHorizonMs(QStringLiteral("20000"));
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        search.setRandomizeSeedsOnStart(false);
        if (!search.canStart() || search.resolvedSearchDevices() != QStringList{QStringLiteral("cpu")})
            throw std::runtime_error("invalid single-worker Speed fixture: " +
                    search.validationMessage().toStdString() + " (" + search.resolvedSearchDevices().join(',').toStdString() + ")");
        auto *const tab = fixture.tabs().current();
        QVariantMap observed, nativeRow;
        bool partialWasWithheld = false, typedReadChangedNothing = true;
        QObject observer;
        QObject::connect(&search, &SearchController::liveRowChanged, &observer, [&] {
            if (!observed.isEmpty() || !search.running() || search.liveRow().isEmpty()) return;
            const auto row = search.liveRow();
            const auto before = tab->setup()->values();
            const auto revision = tab->setup()->revision();
            const auto baseRevision = tab->tas()->baseRevision();
            const auto currentSerial = search.searchSerial();
            const auto result = Send(*control, QStringLiteral("show current best result"));
            typedReadChangedNothing &= tab->setup()->values() == before && tab->setup()->revision() == revision &&
                    tab->tas()->baseRevision() == baseRevision && search.searchSerial() == currentSerial && search.running();
            if (!row.value("attemptsExact").toULongLong()) {
                partialWasWithheld |= Status(result) == "blocked";
                return;
            }
            nativeRow = row;
            observed = result;
            QTimer::singleShot(0, &search, &SearchController::stopSearch);
        });
        QTimer stop;
        stop.setSingleShot(true);
        QObject::connect(&stop, &QTimer::timeout, &search, &SearchController::stopSearch);
        search.startLocalSearch({QStringLiteral("cpu")});
        stop.start(9000);
        const auto serial = search.searchSerial();
        Check(serial != 0 && Until([&] { return !search.running(); }, 12000), "bounded fixture did not finish");
        stop.stop();
        const auto live = observed.value("data").toMap();
        const auto score = nativeRow.value("metrics").toList().value(0).toDouble() * 3.6;
        Check(Status(observed) == "ok" && live.value("phase") == "live" && live.value("winner") == nativeRow.value("winnerSource") &&
              live.value("unit") == "km/h" && std::abs(live.value("value").toDouble() - score) < 1e-10,
              "native scoped live read not identical to the actual worker metadata");
        Check(partialWasWithheld && typedReadChangedNothing, "partial baseline was exposed or live read mutated the setup");
        const auto initialRevision = tab->setup()->revision();
        const auto original = tab->setup()->values();
        const auto base = tab->tas()->baseRevision();
        const auto retained = Send(*control, QStringLiteral("show current best result"));
        Check(Status(retained) == "ok" && retained.value("data").toMap().value("phase") == "last-retained",
              "stopped native cache not correctly identified as retained");
        const auto expected = retained.value("brief").toString();
        std::cout << "Native live: " << observed.value("brief").toString().toStdString() <<
                     "; retained: " << expected.toStdString() << "\n";

        Check(QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(true))) &&
              Until([&] { return voice.ready() && !voice.preparing(); }, 12000), "cannot arm local Voice");
        for (const auto *name : {"best", "retracted"}) {
            QFile pcm(QDir(samples).filePath(QString::fromLatin1(name) + QStringLiteral(".pcm")));
            Check(pcm.open(QFile::ReadOnly), "missing offline PCM");
            const auto body = pcm.readAll();
            Check(body.size() > 32000 && body.size() % 2 == 0 && voice.beginStream(), "cannot start offline audio");
            QElapsedTimer clock;
            clock.start();
            for (qsizetype offset = 0; offset < body.size(); offset += 1280) {
                Check(voice.feedPcm(body.mid(offset, 1280)), "normal-speed input backlogged");
                const auto deadline = std::min(body.size(), offset + 1280) / 32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1, deadline - clock.elapsed())));
            }
            Check(!notice->isVisible() && !trail->isVisible(), "unreleased audio acted or showed settings");
            voice.finish();
            Check(Until([&] { return !voice.finishing() && !voice.listening() &&
                                    bar->property("ticket").toString().isEmpty(); }, 4000), "PCM did not finish");
            const auto brief = label->property("text").toString();
            std::cout << name << " heard '" << bar->property("transcript").toString().toStdString()
                      << "' and '" << brief.toStdString() << "'\n";
            if (QLatin1String(name) == QLatin1String("best"))
                Check(brief == expected && notice->isVisible(), "native compact answer was not presented");
            else
                Check(brief != expected && !brief.contains("km/h"), "corrected speech disclosed a result");
            Check(!bar->property("pendingReview").toBool() && !trail->isVisible() &&
                  !popup->property("visible").toBool() && tab->setup()->values() == original &&
                  tab->setup()->revision() == initialRevision && tab->tas()->baseRevision() == base &&
                  search.searchSerial() == serial && !search.running(),
                  "voice inspection changed the app, launched a search, or opened the typed palette");
        }
    });
}

void CheckBuildOnBestVoice(const QString &model, const QString &samples) {
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(),QStringLiteral("localVoiceControl"));
        auto *notice = FindVisual(window->contentItem(),QStringLiteral("localVoiceNotice"));
        auto *history = window->findChild<EditHistory *>(QStringLiteral("editHistory"));
        Check(bar && notice && history && !voice.ready() && !voice.beginStream(), "unexpected voice controls or device");
        auto &search = fixture.controller();
        search.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"),QStringLiteral("false"));
        history->reset();
        const auto initialSetup = search.setup()->values();
        const auto initialBase = search.tas()->baseRevision();
        const auto serial = search.searchSerial();
        Check(QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))) &&
              Until([&]{return voice.ready() && !voice.preparing();},12000), "cannot arm ordinary Voice");
        QSignalSpy steps(trail,SIGNAL(aboutToAct(QString,int,int)));
        QSignalSpy modelChanges(&search,&SearchController::searchAlgorithmSettingsChanged);
        const auto read = [&]{return search.localBasicBuildOnBest().value().enabled;};
        QObject observer;
        bool realAnchorBefore = false, changeAfter = false;
        // The QVariant report is inspected from actual before/after model
        // signals rather than faking a checkbox state in the fixture.
        QObject::connect(&search,&SearchController::searchAlgorithmSettingsChanged,&observer,[&]{
            if (!read()) return;
            for (const auto &step : steps) {
                if (step.value(0).toString() != QLatin1String("stage-build-on-best")) continue;
                const auto *const row = FindVisual(window->contentItem(),QStringLiteral("autoPromoteBestSwitch"));
                realAnchorBefore = row && row->isVisible() && step.value(2).toInt() > 0;
            }
            changeAfter = realAnchorBefore && trail->property("pointerVisible").toBool();
        });
        double heardScore = 0;
        QObject::connect(&voice,&LocalVoice::proposed,&observer,[&](const QString &, double score) {heardScore=score;});
        const auto feed = [&](const char *name) {
            QFile file(QDir(samples).filePath(QString::fromLatin1(name)+QStringLiteral(".pcm")));
            Check(file.open(QFile::ReadOnly) && voice.beginStream(),"cannot start offline PCM");
            const auto body = file.readAll();
            QElapsedTimer clock;
            clock.start();
            for (qsizetype offset=0;offset<body.size();offset+=1280) {
                Check(voice.feedPcm(body.mid(offset,1280)),"heard command ran behind");
                const auto target=std::min(body.size(),offset+1280)/32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1,target-clock.elapsed())));
            }
            Check(!read() && !trail->isVisible() && !notice->isVisible(),"unfinished utterance acted");
            voice.finish();
            Check(Until([&]{return !voice.finishing() && bar->property("ticket").toString().isEmpty();},3600),
                  "offline speech did not finish");
            std::cout << name << " heard '" << bar->property("transcript").toString().toStdString() <<
                "' score=" << heardScore << "\n";
        };
        feed("enable");
        Check(Until([&]{return read();},5500),"clear voice request did not actuate native setting");
        const auto *const row = FindVisual(window->contentItem(),QStringLiteral("autoPromoteBestSwitch"));
        Check(row && row->property("checked").toBool() && realAnchorBefore && changeAfter &&
              modelChanges.size()==1 && !popup->property("visible").toBool() &&
              !bar->property("pendingReview").toBool() && notice->isVisible() &&
              bar->property("reply") == QStringLiteral("Build on best on") &&
              !search.running() && search.searchSerial()==serial && search.tas()->baseRevision()==initialBase,
              "native toggle, presented cursor, receipt or read-only adjacent state disagreed");
        Check(history->undo() && search.setup()->values()==initialSetup && !read() && !history->canUndo(),
              "real Search-panel action wasn't exactly one scoped native Undo");
        Check(Until([&]{return !trail->isVisible();},1200),"old visual trail did not finish");
        const auto beforeNegative=modelChanges.size();
        feed("retracted");
        Check(Until([&]{return !bar->property("inFlight").toBool();},1500) && !read() &&
              search.setup()->values()==initialSetup && modelChanges.size()==beforeNegative &&
              !popup->property("visible").toBool(), "retracted voice request changed state");
    });
}

void CheckStrategySpeech(const QString &model, const QString &samples) {
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *notice = FindVisual(window->contentItem(), QStringLiteral("localVoiceNotice"));
        auto *label = FindVisual(window->contentItem(), QStringLiteral("localVoiceReceipt"));
        Check(bar && notice && label && !voice.ready() && !voice.beginStream(), "unexpected voice controls or device");
        Check(QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(true))) &&
              Until([&] { return voice.ready() && !voice.preparing(); }, 12000) &&
              bar->property("runOnRelease").toBool(), "cannot enter ordinary local voice mode");
        fixture.controller().setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"), QStringLiteral("false"));
        auto *const tab = fixture.tabs().current();
        const auto revision = tab->setup()->revision();
        const auto previous = tab->setup()->values();
        const auto base = tab->tas()->baseRevision();
        const auto serial = fixture.controller().searchSerial();
        double confidence = 0;
        QObject observer;
        QObject::connect(&voice, &LocalVoice::proposed, &observer,
                [&](const QString &, double score) { confidence = score; });
        for (const auto *name : {"strategy", "selected", "possessive", "retracted"}) {
            const QString variant = QString::fromLatin1(name);
            const bool retracted = variant == QLatin1String("retracted");
            const bool canBeUncertain = variant == QLatin1String("possessive");
            confidence = 0;
            QFile pcm(QDir(samples).filePath(QString::fromLatin1(name) + QStringLiteral(".pcm")));
            Check(pcm.open(QFile::ReadOnly), "missing offline PCM");
            const auto body = pcm.readAll();
            Check(body.size() > 32000 && body.size() % 2 == 0 && voice.beginStream(), "cannot start offline audio");
            QElapsedTimer clock;
            clock.start();
            for (qsizetype offset = 0; offset < body.size(); offset += 1280) {
                Check(voice.feedPcm(body.mid(offset, 1280)), "normal-speed input backlogged");
                const auto deadline = std::min(body.size(), offset + 1280) / 32;
                QTest::qWait(static_cast<int>(std::max<qint64>(1, deadline - clock.elapsed())));
            }
            Check(!notice->isVisible() && !trail->isVisible(), "unreleased audio acted or showed settings");
            voice.finish();
            Check(Until([&] { return !voice.finishing() && !voice.listening() &&
                                    !bar->property("ticket").toString().size(); }, 4000), "PCM did not finish");
            const auto brief = label->property("text").toString();
            const auto heard = bar->property("transcript").toString();
            std::cout << name << " received '" << heard.toStdString() << "' at " << confidence << " and '"
                      << brief.toStdString() << "'\n";
            if (!retracted && (!canBeUncertain || confidence >= .92))
                Check(brief == QStringLiteral("Basic bruteforce · Build on best off") &&
                      notice->isVisible() && notice->y() > window->height() / 2, "native compact answer was not presented");
            else
                Check(!brief.contains(QStringLiteral("Build on best"), Qt::CaseInsensitive),
                      "an uncertain or corrected utterance displayed configuration");
            Check(!bar->property("pendingReview").toBool() && !trail->isVisible() &&
                  !popup->property("visible").toBool() && tab->setup()->values() == previous &&
                  tab->setup()->revision() == revision && tab->tas()->baseRevision() == base &&
                  fixture.controller().searchSerial() == serial && !fixture.controller().running(),
                  "voice inspection changed the app, launched a search, or opened the typed palette");
        }
    });
}

void CheckSpeech(const QString &model, const QString &samples, bool benchmark) {
    using namespace std::chrono;
    QFile cases(QDir(samples).filePath(QStringLiteral("cases.tsv")));
    Check(cases.open(QFile::ReadOnly), "missing voice test manifest");
    const auto load = [&](const QString &file) {
        QFile input(QDir(samples).filePath(file));
        Check(input.open(QFile::ReadOnly), "missing voice fixture");
        return input.readAll();
    };
    LocalVoice voice(model);
    CheckWindow(false, &voice, [&](QQuickWindow *window, QObject *popup, QQuickItem *trail, Fixture &fixture) {
        const auto initialRevision = fixture.tabs().current()->tas()->baseRevision();
        auto *bar = FindVisual(window->contentItem(), QStringLiteral("localVoiceControl"));
        auto *mic = FindVisual(window->contentItem(), QStringLiteral("localVoiceMic"));
        Check(bar && mic && mic->isVisible() && bar->height() <= 29 && bar->width() <= 90, "voice control does not fit the strip");
        Check(!bar->property("armed").toBool() && !voice.ready() && !voice.listening() && !voice.beginStream(),
              "unexpected active voice on startup");
        window->contentItem()->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_V);
        auto *options = bar->findChild<QObject *>(QStringLiteral("localVoiceOptions"));
        Check(options && Until([&] { return options->property("visible").toBool(); }, 600) && !voice.listening(),
              "voice must offer explicit consent without mic");
        auto start = steady_clock::now();
        Check(QMetaObject::invokeMethod(bar, "chooseMode", Q_ARG(QVariant, QVariant(false))), "choose voice review");
        Check(!voice.listening() && Until([&] { return !voice.preparing(); }, 15000) && voice.ready() &&
              bar->property("armed").toBool() && !bar->property("runOnRelease").toBool(),
              "offline model, no mic, and review-only opt-in");
        std::cout << "Cold model creation: " << duration_cast<milliseconds>(steady_clock::now() - start).count()
                  << " ms (not first word latency)\n";
        QObject guard;
        QString proposal, error;
        int proposals = 0, failures = 0;
        double confidence = 0;
        QObject::connect(&voice, &LocalVoice::proposed, &guard, [&](const QString &text, double score) {
            proposal = text; ++proposals;
            confidence = score;
        });
        QObject::connect(&voice, &LocalVoice::failed, &guard, [&](const QString &text) {
            error = text; ++failures;
        });
        Check(voice.beginStream() && !voice.beginStream(), "allowed a second stream");
        Check(!voice.feedPcm(QByteArray(3202, '\0')) && !voice.listening() && failures == 1, "frame budget");
        Check(voice.beginStream() && !voice.feedPcm(QByteArray(3, '\0')) && failures == 2, "odd PCM frame");
        Check(voice.beginStream(), "start overload trial");
        for (int i = 0; i < 10; ++i) Check(voice.feedPcm(QByteArray(3200, '\0')), "queued packet");
        Check(!voice.feedPcm(QByteArray(3200, '\0')) && !voice.listening() && failures == 3, "queue cap");
        Check(voice.beginStream(), "start user correction trial");
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
        Check(Until([&] { return popup->property("visible").toBool(); }) && !voice.listening() && !voice.finishing(),
              "typed palette did not take priority over listening");
        QTest::keyClick(window, Qt::Key_Escape);
        Check(Until([&] { return bar->property("available").toBool(); }), "typed palette did not release voice focus");
        Check(voice.beginStream() && voice.feedPcm(QByteArray(3200, '\0')), "start cancelled trial");
        voice.finish();
        voice.cancel();
        QTest::qWait(50);
        Check(proposals == 0 && failures == 3 && !voice.finishing(), "cancelled result delivered");
        Check(voice.beginStream() && voice.feedPcm(QByteArray(3200, '\0')), "start silence trial");
        voice.finish();
        Check(Until([&] { return !voice.finishing(); }, 3000) && failures == 4 && proposals == 0,
              "silence produced text");

        auto *history = window->findChild<EditHistory *>(QStringLiteral("editHistory"));
        Check(history != nullptr, "missing Undo history");
        const auto before = BrakeFixture(fixture.controller());
        history->reset();
        int matched = 0, positive = 0, negative = 0, falseSuggestions = 0, executed = 0;
        bool sent = false;
        std::vector<qint64> tailUs;
        auto *selector = FindVisual(window->contentItem(), "modifierPassSelector");
        auto *notice = FindVisual(window->contentItem(), "localVoiceNotice");
        Check(selector && notice && bar->width() < 65, "oversized mic or no scene-local answer");
        QObject *const selectionPopup = selector->property("popup").value<QObject *>();
        Check(selectionPopup != nullptr, "missing real pass dropdown");
        QSignalSpy arrivals(trail, SIGNAL(aboutToAct(QString,int,int)));
        QSignalSpy actuated(trail, SIGNAL(observed(QString,int,int)));
        QSignalSpy openSignals(selectionPopup, SIGNAL(visibleChanged()));
        QSignalSpy selectedSignals(selector, SIGNAL(currentIndexChanged()));
        QSignalSpy saves(&fixture.controller(), &SearchController::modifierPassesChanged);
        Check(arrivals.isValid() && actuated.isValid() && openSignals.isValid() && selectedSignals.isValid(),
              "invalid native interception test");
        QByteArray exactPcm, reviewPcm;
        auto feed = [&](const QByteArray &pcm, Proof &proof, bool capture) {
            Check(voice.beginStream(), "cannot start a second phrase");
            for (int offset = 0; offset < pcm.size(); offset += 1280) {
                if (!voice.feedPcm(pcm.mid(offset, 1280))) throw std::runtime_error("PCM queue overflow");
                if (capture) {
                    if (offset % 3840 == 0) proof.capture(window, trail);
                    const int endMs = std::min(int(pcm.size()), offset + 1280) / 32;
                    QTest::qWait(std::max(1, endMs - int(proof.clock.elapsed())));
                } else QTest::qWait(benchmark ? 40 : 10);
            }
            Check(fixture.controller().modifierPasses() == before && !trail->isVisible() &&
                  !popup->property("visible").toBool(), "partial speech acted or opened a modal panel");
            if (capture) proof.capture(window, trail);
        };
        auto saveProof = [&](Proof &proof, const QByteArray &pcm) {
            proof.save();
            QFile file(proof.path + "/fixture.pcm");
            Check(file.open(QIODevice::WriteOnly) && file.write(pcm) == pcm.size(), "save fixture");
        };
        while (!cases.atEnd()) {
            const auto row = QString::fromUtf8(cases.readLine()).trimmed().split(u'\t');
            Check(row.size() == 3, "bad fixture manifest row");
            const QByteArray pcm = load(row[0]);
            QString problem;
            const auto expected = ParseLocalIntent(row[2], problem);
            const bool commandMode = row[2].contains(QStringLiteral("passes"));
            bar->setProperty("runOnRelease", commandMode);
            confidence = 0;
            proposal.clear();
            error.clear();
            const auto replies = proposals + failures;
            arrivals.clear(); actuated.clear(); openSignals.clear(); selectedSignals.clear(); saves.clear();

            Proof spoken;
            const bool exact = row[2] == kBrake;
            const bool protectedNegative = row[2] == QStringLiteral("do not ") + kBrake;
            const bool capture = spoken.enabled() && row[1] == "slt" && (exact || protectedNegative);
            if (exact) exactPcm = pcm;
            if (row[2] == "set horizon to two seconds") reviewPcm = pcm;
            if (capture) {
                spoken.path += exact ? "/voice" : "/negative";
                spoken.clock.start();
            }
            feed(pcm, spoken, capture);
            QEventLoop loop;
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(&voice, &LocalVoice::proposed, &loop, &QEventLoop::quit);
            QObject::connect(&voice, &LocalVoice::failed, &loop, &QEventLoop::quit);
            QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
            deadline.start(3000);
            QElapsedTimer action;
            action.start();
            const auto clipRelease = capture ? spoken.clock.elapsed() : 0;
            start = steady_clock::now();
            voice.finish();
            loop.exec();
            tailUs.push_back(duration_cast<microseconds>(steady_clock::now() - start).count());
            Check(proposals + failures == replies + 1 && !voice.listening() && !voice.finishing(),
                  "one final or rejection per phrase");
            Check(fixture.viewer().playbackSpeed() == 1 && !fixture.controller().running() &&
                  fixture.tabs().current()->tas()->baseRevision() == initialRevision &&
                  !popup->property("visible").toBool(), "audio changed settings or opened a dialog");
            if (!proposal.isEmpty()) Check(bar->property("transcript").toString() == proposal, "receipt lost the actual transcript");
            const auto actual = ParseLocalIntent(proposal, problem);
            const bool same = expected && actual && actual->action == expected->action &&
                              actual->integer == expected->integer && actual->rate == expected->rate &&
                              actual->argument == expected->argument;
            if (commandMode) {
                qint64 committed = -1;
                if (exact && same) {
                    Check(fixture.controller().modifierPasses() == before && trail->property("active").toBool() &&
                          bar->property("reply").toString().isEmpty(), "prepared speech claimed an edit");
                    int visibleStaged = 0;
                    while (action.elapsed() < (capture ? 6100 : 4700)) {
                        const auto t = action.elapsed();
                        const bool committedNow = fixture.controller().modifierPasses() == WithBrakeOff(before);
                        if (!committedNow) {
                            Check(fixture.controller().modifierPasses() == before && saves.isEmpty(),
                                  "a partial pass edit was saved");
                            for (int i = 2; i < 5; ++i) {
                                auto *box = FindVisual(window->contentItem(), QStringLiteral("modifierPassEnabled%1").arg(i));
                                if (box && box->isVisible() && !box->property("checked").toBool() &&
                                    box->property("text").toString().contains("pending"))
                                    visibleStaged |= 1 << (i-2);
                            }
                        } else if (committed < 0) committed = t;
                        Check(!popup->property("visible").toBool(), "default voice opened a text box");
                        if (capture) spoken.capture(window, trail);
                        if (committed >= 0 && (!capture || t - committed > 1720)) break;
                        QTest::qWait(capture && committed >= 0 ? 57 : 8);
                    }
                    Check(committed > 730 && saves.size() == 1 && visibleStaged == 7 &&
                          bar->property("reply") == "Disabled 3 brake passes" &&
                          notice->isVisible() && notice->y() > window->height()/2,
                          "missing committed batch, per-row pending controls, or scene answer");
                    VerifyPassTrail(arrivals, actuated, openSignals, selectedSignals);
                    if (capture) {
                        saveProof(spoken, pcm);
                        std::cout << "Voice proof release " << clipRelease << " ms; checked commit +" << committed << " ms\n";
                    }
                    Check(QMetaObject::invokeMethod(bar, "undo") &&
                          Until([&] { return fixture.controller().modifierPasses() == before; }, 4600) && !history->canUndo(),
                          "guided Undo did not restore exactly one batch");
                    ++executed;
                } else {
                    Check(!trail->isVisible() && fixture.controller().modifierPasses() == before &&
                          !history->canUndo() && !bar->property("canCancel").toBool(),
                          "negative audio navigated or edited");
                    if (capture) {
                        Check(protectedNegative && bar->property("showReply").toBool() &&
                              bar->property("reply") == "Not run", "protected sentence missing concise feedback");
                        while (action.elapsed() < 1750) {
                            spoken.capture(window, trail);
                            QTest::qWait(92);
                        }
                        saveProof(spoken, pcm);
                        std::cout << "Negative proof release " << clipRelease << " ms, no pointer or edit\n";
                    }
                }
                std::cout << "compound " << row[1].toStdString() << " [" << row[2].toStdString() << "] -> "
                          << (proposal.isEmpty() ? "rejected" : proposal.toStdString())
                          << " min-conf=" << confidence << " executed=" << (committed >= 0) << '\n';
            }
            if (expected) { ++positive; if (same) ++matched; }
            else { ++negative; if (actual) ++falseSuggestions; }
            if ((expected && !same) || (!expected && actual))
                std::cout << "  " << row[1].toStdString() << " [" << row[2].toStdString() << "] -> "
                          << (proposal.isEmpty() ? "rejected" : proposal.toStdString()) << '\n';
            if (!sent && same && actual->action == LocalAction::Speed) {
                Check(QMetaObject::invokeMethod(bar, "openDetails") && Until([&] { return popup->property("visible").toBool(); }),
                      "opt-in transcript inspection");
                auto *field = window->activeFocusItem();
                Check(field && field->objectName() == "localCommandField" && field->property("text") == proposal,
                      "editable voice transcript not carried into the palette");
                QTest::keyClick(window, Qt::Key_Return);
                Check(fixture.viewer().playbackSpeed() == actual->rate, "spoken proposal + explicit Enter");
                fixture.viewer().setPlaybackSpeed(1);
                QTest::keyClick(window, Qt::Key_Escape);
                Check(Until([&] { return !popup->property("visible").toBool() && bar->property("available").toBool(); }),
                      "transcript detail did not return to the compact bar");
                sent = true;
            }
        }
        Check(!exactPcm.isEmpty(), "missing guarded test audio");
        // Production Escape shortcut cancels a decoded pass plan mid-flight.
        bar->setProperty("runOnRelease", true);
        Proof noCapture;
        feed(exactPcm, noCapture, false);
        voice.finish();
        Check(Until([&] { return trail->property("active").toBool(); }, 900), "no prepared command to cancel");
        Check(Until([&] { return trail->property("targetKey") == "stage-pass" &&
                                 trail->property("landed").toBool(); }, 2100),
              "no provisional row offered for Escape");
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::qWait(390);
        Check(fixture.controller().modifierPasses() == before && !history->canUndo() &&
              !trail->property("active").toBool(), "Escape applied the prepared pass change");
        // An intervening setup edit invalidates both the cue and native
        // transaction; visually indistinguishable edits still use a revision.
        feed(exactPcm, noCapture, false);
        voice.finish();
        Check(Until([&] { return trail->property("active").toBool(); }, 900), "no prepared command to race");
        fixture.controller().setModifierPassSetting(2, "brakeEnabled", "false");
        const auto revised = fixture.controller().modifierPasses();
        QTest::qWait(365);
        Check(fixture.controller().modifierPasses() == revised && !trail->isVisible(), "stale cue overwrote manual work");
        fixture.controller().setModifierPassSetting(2, "brakeEnabled", "true");
        history->reset();
        // Stationary or disabled guidance bypasses the presentation
        // gate but retains exactly the same native operation and result.
        popup->setProperty("cueMode", 1);
        feed(exactPcm, noCapture, false);
        voice.finish();
        Check(Until([&] { return !voice.finishing(); }, 900) && fixture.controller().modifierPasses() == WithBrakeOff(before) &&
              !trail->property("active").toBool() && !trail->property("pointerVisible").toBool(),
              "reduced motion unnecessarily held the transaction");
        Check(QMetaObject::invokeMethod(bar, "undo") && fixture.controller().modifierPasses() == before, "reduced motion Undo");
        popup->setProperty("cueMode", 0);
        auto *dock = FindVisual(window->contentItem(), "dockSpace");
        Check(dock && dock->setProperty("hideAll", true), "could not hide dock for fallback test");
        feed(exactPcm, noCapture, false);
        voice.finish();
        Check(Until([&] { return !voice.finishing() && bar->property("reply") == "No visible control"; }, 900) &&
              fixture.controller().modifierPasses() == before && !trail->property("pointerVisible").toBool() &&
              dock->property("hideAll").toBool(), "hidden dock triggered a surprise mutation");
        dock->setProperty("hideAll", false);
        Check(!reviewPcm.isEmpty(), "missing speech review fixture");
        const auto horizon = fixture.controller().simulationHorizonMs();
        feed(reviewPcm, noCapture, false);
        voice.finish();
        Check(Until([&] { return bar->property("pendingReview").toBool(); }, 900) &&
              !popup->property("visible").toBool() && fixture.controller().simulationHorizonMs() == horizon,
              "sensitive voice action bypassed optional review handoff");
        Check(Until([&] { return bar->property("showReply").toBool(); }, 1200) && notice->isVisible() &&
              !popup->property("visible").toBool(), "inline review opened a top text box");
        QTest::keyClick(window, Qt::Key_Return);
        Check(fixture.controller().simulationHorizonMs() == horizon, "ordinary Enter approved sensitive speech");
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        Check(fixture.controller().simulationHorizonMs() == "2000" && !popup->property("visible").toBool(),
              "explicit inline approval lost its scoped ticket");
        fixture.controller().setSimulationHorizonMs(horizon);
        std::cout << "Exact intents: " << matched << "/" << positive << "; negatives with a valid suggestion: "
                  << falseSuggestions << "/" << negative << "; correct automatic actions: " << executed << "\n";
        Check(positive == 36 && negative == 12 && sent && executed == 2 && falseSuggestions == 0,
              "voice control corpus or end-to-end gesture missing");
        if (benchmark) {
            std::sort(tailUs.begin(), tailUs.end());
            auto percentile = [&](double p) {
                return tailUs[static_cast<std::size_t>(std::ceil(p * tailUs.size())) - 1] / 1000.0;
            };
            std::cout << "release to proposal/rejection n=" << tailUs.size() << " p50=" << percentile(.50)
                      << " p95=" << percentile(.95) << " p99=" << percentile(.99) << " ms\n";
        }
    });
}
#endif

void Benchmark() {
    Fixture fixture;
    LocalControl local(fixture.tabs());
    auto &viewer = fixture.viewer();
    const QString fast = QStringLiteral("speed 2x");
    const QString normal = QStringLiteral("speed 1x");
    Measure("direct controller rate + readback", 20000, [&](int i) {
        const double value = i % 2 ? 2 : 1;
        viewer.setPlaybackSpeed(value);
        if (viewer.playbackSpeed() != value) throw std::runtime_error("rate benchmark failed");
    });
    Measure("begin + parse rate + execute + reply", 20000, [&](int i) {
        const auto r = Send(local, i % 2 ? fast : normal);
        if (Status(r) != QStringLiteral("ok")) throw std::runtime_error("dispatch benchmark failed");
    });
    EditHistory history;
    history.setController(&fixture.controller());
    history.setViewer(&fixture.viewer());
    local.bindHistory(&history);
    const auto initial = BrakeFixture(fixture.controller());
    history.reset();
    Measure("10-pass query + disable three + save + Undo record", 1000, [&](int) {
        const auto response = Send(local, kBrake);
        if (response.value("data").toMap().value("changed").toInt() != 3)
            throw std::runtime_error("pass benchmark failed");
    }, [&](int i) {
        if (i || fixture.controller().modifierPasses() != initial) {
            if (!history.undo() || fixture.controller().modifierPasses() != initial)
                throw std::runtime_error("benchmark undo failed");
        }
    });
    Measure("begin + status + reply", 20000, [&](int) {
        if (Status(Send(local, QStringLiteral("status"))) != QStringLiteral("ok"))
            throw std::runtime_error("status benchmark failed");
    });
    Measure("begin + list tabs + reply", 20000, [&](int) {
        if (Status(Send(local, QStringLiteral("list tabs"))) != QStringLiteral("ok"))
            throw std::runtime_error("list benchmark failed");
    });
    Measure("stage + confirm horizon, no human dwell", 3000, [&](int i) {
        const auto r = Send(local, i % 2 ? QStringLiteral("horizon 10s") : QStringLiteral("horizon 12s"));
        if (Status(local.confirm(Ticket(r))) != QStringLiteral("ok")) throw std::runtime_error("horizon benchmark failed");
    });
    // The existing local API as a separate reference. Its JSON response has
    // richer tab data, so this is not a claim about a protocol-wide speedup.
    McpBridge mcp(fixture.tabs(), &WindowEngine(), true);
    Check(mcp.listening(), "benchmark MCP bridge");
    QLocalSocket socket;
    socket.connectToServer(McpSocketName());
    Check(socket.waitForConnected(1000), "benchmark socket");
    const auto rpc = [&](int id) {
        QJsonObject request{{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
                            {"params", QJsonObject{{"name", "list_tabs"}, {"arguments", QJsonObject{}}}}};
        socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        socket.flush();
        QElapsedTimer timer;
        timer.start();
        while (!socket.canReadLine() && timer.elapsed() < 1500) QCoreApplication::processEvents();
        const auto reply = QJsonDocument::fromJson(socket.readLine()).object();
        if (reply.value("id").toInt(-1) != id || !reply.contains("result") ||
            reply.value("result").toObject().value("isError").toBool())
            throw std::runtime_error("benchmark MCP response mismatch");
    };
    Measure("MCP list_tabs in process via local socket", 2500, rpc);
}

#ifdef FOREVERTAS_LOCAL_VOICE
void CheckVoice050Native(const QString &packs,const QString &model) {
    using namespace forevertas;
    Check(qEnvironmentVariable("SDL_AUDIODRIVER")==QStringLiteral("dummy") &&
          qEnvironmentVariable("QT_QPA_PLATFORM")==QStringLiteral("offscreen"),"synthetic audio/offscreen environment required");
    // Pure state and label checks also exercise exhaustion and cross-run
    // invalidation independently of whatever maps have been installed.
    viewer::JumpHistory history;
    history.record(1,"a",0,2000);history.record(1,"a",2000,4500);
    Check(history.back(1,"a",4600)==2000&&history.back(1,"a",2000)==0&&history.back(1,"a",200)==0,"history stack + saturation");
    history.record(1,"a",100,5000);
    Check(history.back(1,"b",4500)==3500,"different selected run leaked a prior jump");
    history.record(1,"b",1100,6000);
    Check(history.back(2,"b",4500)==3500,"reloaded replay leaked a prior jump");
    QVariantList choices{QVariantMap{{"label","Car pose"},{"id","car_pose"}},QVariantMap{{"label","Velocity"},{"id","velocity"}}};
    QStringList labels;
    Check(app::ResolveOption(choices,"pose",labels,true).value().value("id")=="car_pose","unique whole-word pose shorthand");
    choices.append(QVariantMap{{"label","Wheel pose"},{"id","wheel_pose"}});
    Check(!app::ResolveOption(choices,"pose",labels,true)&&!app::ResolveOption(choices,"pos",labels,true),"ambiguous or fragment pose matched");
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *,QQuickItem *,Fixture &fixture){
        auto *bar=FindVisual(window->contentItem(),QStringLiteral("localVoiceControl"));
        auto *mic=FindVisual(window->contentItem(),QStringLiteral("localVoiceMic"));
        Check(bar&&mic,"shipped microphone affordance absent");
        AppPreferences::Instance().setPacksDirectory(packs);
        auto &guide=GuidedRun::Instance();guide.attach(nullptr,fixture.object(),nullptr);guide.start();
        Check(Until([&]{return !guide.opening();},30000)&&guide.active()&&guide.problem().isEmpty(),"could not open A12");
        auto &race=fixture.viewer(); Check(Until([&]{return race.loaded()&&!race.loading()&&race.tickCount()>1000;},25000),"A12 not loaded");
        guide.close();race.pause();
        LocalControl local(fixture.tabs());
        const auto readings=[](QString a,QString b){return QVariantList{
            // Both readings within the module's evidence margin (3 nats under the best).
            QVariantMap{{"text",a},{"score",-12.4}},QVariantMap{{"text",b},{"score",-13.7}}};};
        const auto selectedBefore=fixture.controller().evaluationTargetId();
        const auto clockBefore=race.timeMs();const auto ticket=local.begin();
        auto rank=[&](const QString&a,const QString&b,const QString&w) {
            return local.resolveSpeechAlternatives(ticket,readings(a,b),w);
        };
        Check(rank("set target to pose","choose the car pose target","change the target to pose").value("status")=="ok","live Car pose grounding rejected consistent names");
        Check(rank("go to twelve point five seconds","go to twelve point five five seconds","go to 12.5").value("status")=="disagree","conflicting decimal accepted");
        Check(rank("play","pause","play").value("status")=="disagree","competing actions accepted");
        Check(rank("set target to pose","choose the car pose target","set target to velocity").value("status")=="disagree","changed independent witness accepted");
        Check(rank("disable pass 999","disable pass nine hundred ninety nine","disable pass 999").value("status")=="unsupported","absent pass accepted");
        Check(local.resolveSpeechAlternatives("stale",readings("play","play"),"play").value("status")!="ok","stale live tab ticket accepted");
        Check(race.timeMs()==clockBefore&&fixture.controller().evaluationTargetId()==selectedBefore,"read-only ranking changed live state");
        local.cancel();
        std::cout<<"A12 live N-best: same target ID accepted; incompatible actions, numeric conflict, missing pass and stale ticket all failed closed, no mutation\n";
        auto act=[&](const QString &s){const auto answer=local.submit(local.begin(),s);
            Check(answer.value("status")==QStringLiteral("ok"),"typed action refused");};
        act("go to zero");Check(race.timeMs()==0,"did not seek to zero");
        act("go to two seconds");Check(race.timeMs()==2000,"spoken two-second seek");
        act("go to five seconds");Check(race.timeMs()==5000,"five-second seek");
        race.setCurrentTick(507); // normal play/step must not add another position
        act("go back in time");Check(race.timeMs()==2000,"Back must pop a real jump, not last frame");
        act("go back");Check(race.timeMs()==0,"Back did not pop preceding jump");
        race.setCurrentTick(450);
        act("go back");Check(race.timeMs()==3500,"empty jump history must use 1s fallback");
        act("rewind two seconds");Check(race.timeMs()==1500,"explicit duration must not use history");
        act("go to eight seconds");
        act("go back two seconds");Check(race.timeMs()==6000,"explicit go back duration accidentally popped history");
        const int original=fixture.tabs().currentIndex();
        const int copy=fixture.tabs().duplicateTab(original);
        Check(copy!=original && Until([&]{return fixture.viewer().loaded()&&!fixture.viewer().loading()&&fixture.viewer().tickCount()>1000;},30000),"duplicate A12 viewer unavailable");
        fixture.viewer().pause();fixture.viewer().setTimeMs(8000);
        act("go back");Check(fixture.viewer().timeMs()==7000,"other tab inherited a jump from the original");
        fixture.tabs().setCurrentIndex(original);
        act("go back");Check(race.timeMs()==8000,"original tab did not retain its own jump stack");
        fixture.tabs().closeTab(copy);
        std::cout<<"A12 native: 0 -> 2000 -> 5000; from 5070 Back -> 2000 -> 0; empty at 4500 -> 3500; timed rewind -> 1500\n";
        Check(QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(false))) &&
              Until([&]{return voice.ready()&&!voice.preparing();},18000),"could not arm local model");
        mic->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        Check(!voice.listening(),"Space started the microphone while the mic was focused");
        window->contentItem()->forceActiveFocus();
        QSignalSpy start(&voice,&LocalVoice::utteranceStarted);
        auto key=[&](QEvent::Type type,bool repeat){
            QKeyEvent e(type,Qt::Key_V,Qt::NoModifier,QStringLiteral("v"),repeat,1);QCoreApplication::sendEvent(window,&e);
            QCoreApplication::processEvents();};
        key(QEvent::KeyPress,false);Check(voice.listening()&&start.count()==1,"physical V did not start exactly once");
        for(int i=0;i<5;++i){QTest::qWait(35);key(QEvent::KeyRelease,true);key(QEvent::KeyPress,true);
            Check(voice.listening()&&start.count()==1,"synthetic repeat ended/restarted PTT");}
        key(QEvent::KeyRelease,false);
        Check(!voice.listening()&&start.count()==1&&Until([&]{return !voice.finishing();},14000),"genuine release did not end exactly once");
        QMetaObject::invokeMethod(bar,"disarm");
        // Leave the independently tested typed palette fixture at its
        // normal playback speed after loading and duplicating the guided run.
        race.setPlaybackSpeed(1.0);Check(race.playbackSpeed()==1.0,"could not restore typed palette fixture");
        std::cout<<"Shipped QML: one physical press + 5 repeat release/press pairs + 1 release -> exactly one utterance, dummy SDL capture only\n";
    });
}
#endif

#ifdef FOREVERTAS_LOCAL_VOICE
void DumpVoice050Decodes(const QString& model,const QString&set,const QString&transport){
    using namespace forevertas::app;
    auto decoder=MakeLocalRecognizer();Check(decoder->prepare(model),"unable to warm the shipped Moonshine decoder");
    QFile rows(set);Check(rows.open(QFile::ReadOnly),"synthetic manifest unavailable");
    while(!rows.atEnd()){
        const auto cells=QString::fromUtf8(rows.readLine()).trimmed().split('\t');if(cells.size()!=2)continue;
        QFile file(cells[1]);Check(file.open(QFile::ReadOnly),"synthetic PCM unavailable");auto bytes=file.readAll();
        Check(bytes.size()>0&&bytes.size()<=1152000&&bytes.size()%2==0,"invalid bounded synthetic clip");
        decoder->setReplyVocabulary({});decoder->reset();int packet=0;
        for(qsizetype offset=0;offset<bytes.size();){
            constexpr int sizes[]{478,2174,106,3200,1298,12,512};
            const int count=transport=="native-blocks"?1280:sizes[packet++%7];auto slice=bytes.mid(offset,count);offset+=slice.size();
            QString draft,stable;Check(decoder->push(slice,draft,stable),"native decoder refused synthetic packet");
        }
        auto final=decoder->finalize(true);
        const QJsonObject row{{"key",cells[0]},{"text",final.text},{"partial_trace",final.evidence.value("partial_trace")},
                                  {"frames",final.evidence.value("frames_16khz")},{"stable",final.finalRepeated},{"confidence",final.evidence.value("confidence")}};
        std::cout<<QJsonDocument(row).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
    }
}
// Synthetic keys scoped to this test's own active window; never use a real mic.
void CheckVoiceRepeatEdges(const QString &model){
    using namespace forevertas::app;
    Check(qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy","synthetic capture backend required");
    const bool x11=QGuiApplication::platformName()=="xcb";
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *,QQuickItem *,Fixture &){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        Check(bar&&window->isActive(),"voice repeat QA window inactive");
        auto choose=[&](bool always,bool toggle){
            Check(QMetaObject::invokeMethod(bar,"switchMode",Q_ARG(QVariant,QVariant(always))),"select capture mode");
            bar->setProperty("toggleGesture",toggle);
            Check(Until([&]{return voice.ready()&&(always?voice.monitoring():!voice.capturing());},20000),"capture mode unavailable");
            window->contentItem()->forceActiveFocus();
        };
        auto key=[&](QEvent::Type type,quint64 stamp,bool repeat=false){
            QKeyEvent e(type,Qt::Key_V,Qt::NoModifier,55,0,0,"v",repeat);
            e.setTimestamp(stamp);QCoreApplication::sendEvent(window,&e);
        };
        auto repeats=[&](quint64 base){
            for(int i=1;i<=5;++i){
                const auto t=base+quint64(i*40);
                // The second/fourth pair simulate X11 core repeats whose
                // flags Qt cannot infer because events arrived separately.
                const bool marked=!x11 || i%2!=0;
                key(QEvent::KeyRelease,t,marked);key(QEvent::KeyPress,t,marked);
            }
        };
        auto released=[&](quint64 t){key(QEvent::KeyRelease,t);QTest::qWait(35);};
        auto settle=[&]{Check(Until([&]{return !voice.finishing();},8000),"decoder did not settle");};
        choose(false,false);
        QSignalSpy starts(&voice,&LocalVoice::utteranceStarted);
        key(QEvent::KeyPress,1000);repeats(1000);
        Check(voice.listening()&&voice.capturing()&&starts.size()==1,"a repeat opened or finalized a held PTT command");
        released(1500);Check(!voice.capturing(),"true PTT release did not close the mic");settle();
        choose(false,true);starts.clear();key(QEvent::KeyPress,2000);repeats(2000);released(2500);
        Check(voice.capturing()&&starts.size()==1,"a repeat toggled PTT or physical release ended it");
        key(QEvent::KeyPress,2700);released(2750);Check(!voice.capturing(),"second physical toggle did not stop PTT");settle();
        choose(true,false);key(QEvent::KeyPress,3000);repeats(3000);
        Check(!voice.capturing(),"push-to-mute resumed on a repeat");released(3500);
        Check(Until([&]{return voice.monitoring();}),"push-to-mute did not resume on true release");
        choose(true,true);key(QEvent::KeyPress,4000);repeats(4000);released(4500);
        Check(!voice.capturing(),"a repeat re-enabled muted continuous capture");
        key(QEvent::KeyPress,4600);released(4650);Check(Until([&]{return voice.monitoring();}),"toggle unmute failed");
        // Preserve two separate rapid taps; identical scan does not imply
        // repeat when the release and new press have different timestamps.
        key(QEvent::KeyPress,4700);key(QEvent::KeyRelease,4720);key(QEvent::KeyPress,4724);released(4750);
        Check(Until([&]{return voice.monitoring();}),"genuine rapid physical presses were coalesced");
        QMetaObject::invokeMethod(bar,"disarm");
    },false);
}

void CheckVoiceInputFields(const QString &model){
    using namespace forevertas::app;
    Check(qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy" && qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen",
          "requires offscreen dummy capture");
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *,QQuickItem *,Fixture &fixture){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *prefs=window->findChild<QObject *>("preferencesDialog");
        auto *rc=window->findChild<QObject *>("raceControls");
        Check(bar&&prefs&&rc,"voice field fixture");
        Check(QMetaObject::invokeMethod(bar,"switchMode",Q_ARG(QVariant,QVariant(false))) &&
              Until([&]{return voice.ready();},20000),"arm manual PTT without opening mic");
        auto captureF8=[&](Qt::KeyboardModifiers mods,const QString &label) {
            prefs->setProperty("section",0);
            Check(QMetaObject::invokeMethod(prefs,"open"),"open Controls");
            QQuickItem *button=nullptr;
            Check(Until([&]{button=FindVisual(window->contentItem(),"key_voiceTalk_0");return button&&button->isVisible()&&button->width()>1;}),
                  "native key_voiceTalk_0 not visible");
            // Activate through the actual bound control, not setBinding().
            Check(QMetaObject::invokeMethod(button,"click"),"could not select voice-key binding");
            Check(prefs->property("capturing").isValid() && !prefs->property("capturing").isNull(),"capture field not armed");
            QTest::keyClick(window,Qt::Key_F8,mods);
            const bool labelSettled=Until([&]{return button->property("text").toString()==label;},700);
            const auto first=rc->property("bindings").toMap().value("voiceTalk").toList().value(0).toMap();
            std::cout<<"Injected "<<label.toStdString()<<" stored key="<<first.value("key").toInt()
                     <<" modifiers="<<first.value("modifiers").toInt()<<" displayed=["<<button->property("text").toString().toStdString()<<"]\n";
            Check(labelSettled,"shortcut label differs from physical F8 chord");
            Check(first.value("key").toInt()==Qt::Key_F8&&first.value("modifiers").toInt()==int(mods),"stored F8 mask differs from label");
            Check(QMetaObject::invokeMethod(prefs,"close")&&Until([&]{return bar->property("available").toBool();}),"close Controls");
            window->contentItem()->forceActiveFocus();
            const auto other=mods==Qt::NoModifier?Qt::AltModifier:Qt::NoModifier;
            QTest::keyPress(window,Qt::Key_F8,other);Check(!voice.capturing(),"wrong F8 chord triggered");
            QTest::keyRelease(window,Qt::Key_F8,other);
            QTest::keyPress(window,Qt::Key_F8,mods);Check(voice.capturing(),"displayed F8 chord did not trigger");
            QTest::keyRelease(window,Qt::Key_F8,mods);
            Check(Until([&]{return !voice.finishing()&&!voice.capturing();}),"F8 release did not finish");
        };
        captureF8(Qt::NoModifier,"F8");captureF8(Qt::AltModifier,"Alt+F8");
        Check(QMetaObject::invokeMethod(rc,"resetAll"),"restore V");
        // Mount the production Devices component with the real search controller;
        // the CPU editor itself, not a stand-in TextField, must reject V.
        QQmlComponent devices(qmlEngine(window),QUrl("qrc:/qt/qml/ForeverTAS/qml/SearchDevices.qml"));
        std::unique_ptr<QObject> owned(devices.createWithInitialProperties({
            {"controller",QVariant::fromValue(static_cast<QObject*>(&fixture.controller()))},{"openId","cpu"}}));
        auto *panel=qobject_cast<QQuickItem*>(owned.get());Check(panel,qPrintable(devices.errorString()));
        panel->setParentItem(window->contentItem());panel->setWidth(480);panel->setZ(5000);
        auto *workers=FindVisual(panel,"cpuWorkerCountField");Check(workers&&workers->isEnabled(),"native CPU worker field missing");
        workers->forceActiveFocus();Check(workers->hasActiveFocus(),"CPU field has no focus");
        QMetaObject::invokeMethod(workers,"selectAll");QTest::keyClick(window,Qt::Key_6);
        Check(workers->property("text").toString()=="6","did not establish six workers");
        QTest::keyClick(window,Qt::Key_Home);QTest::keyClick(window,Qt::Key_V);QTest::keyClick(window,Qt::Key_X);
        Check(workers->property("text").toString()=="6"&&!voice.capturing(),"V changed numeric input or opened microphone");
        QTest::keyClick(window,Qt::Key_End);QTest::keyClick(window,Qt::Key_4);
        Check(workers->property("text").toString()=="64","numeric editing was blocked");
        auto exercise=[&](const QString &file,const QVariantMap &props,const QString &child,const QByteArray &typed){
            QQmlComponent example(qmlEngine(window),QUrl("qrc:/qt/qml/ForeverTAS/qml/"+file));
            std::unique_ptr<QObject> o(example.createWithInitialProperties(props));auto *root=qobject_cast<QQuickItem*>(o.get());
            Check(root,qPrintable(example.errorString()));root->setParentItem(window->contentItem());root->setWidth(230);root->setZ(5001);
            auto *edit=child.isEmpty()?root:FindVisual(root,child);Check(edit,"no numeric editor");
            edit->forceActiveFocus();Check(edit->hasActiveFocus(),"numeric editor not focused");
            QMetaObject::invokeMethod(edit,"selectAll");
            for(const auto ch:typed)QTest::keyClick(window,ch);
            Check(edit->property("text").toString()==QString::fromLatin1(typed),"valid numeric syntax was swallowed");
            QTest::keyClick(window,Qt::Key_V);
            Check(edit->property("text").toString()==QString::fromLatin1(typed) && !voice.capturing(),
                  "invalid V reached numeric field or capture");
        };
        exercise("settings/ScrubNumberField.qml",{{"integer",true}},{},QByteArray("-9223372036854775807"));
        exercise("settings/ScrubNumberField.qml",{{"integer",false},{"decimals",4}},{},QByteArray("-6.25"));
        exercise("SliderValueField.qml",{{"from",-100.},{"to",100.}},{},QByteArray("-.5"));
        exercise("settings/WindowTimeField.qml",{{"fieldObjectName","testClock"},{"value","500"}},"testClock",QByteArray("0:00.50 s"));
        QMetaObject::invokeMethod(bar,"disarm");
    },false);
}
void CheckVoiceInputModes(const QString &model){
    using namespace forevertas::app;
    Check(qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy" && qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen",
          "requires isolated dummy capture; never use a real microphone for this check");
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *popup,QQuickItem *,Fixture &){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        auto *mic=FindVisual(window->contentItem(),"localVoiceMic");
        auto *toggle=FindVisual(window->contentItem(),"voiceListenToggle");
        auto *rc=window->findChild<QObject *>("raceControls");
        Check(bar&&mic&&toggle&&rc,"voice controls missing");
        auto key=[&](Qt::Key k,bool down,Qt::KeyboardModifiers m=Qt::NoModifier){
            if(down)QTest::keyPress(window,k,m);else QTest::keyRelease(window,k,m);
        };
        auto invoke=[&](const char *name,bool b){Check(QMetaObject::invokeMethod(bar,name,Q_ARG(QVariant,QVariant(b))),name);};
        Check(!voice.capturing()&&!voice.monitoring(),"opened a mic on startup");
        window->contentItem()->forceActiveFocus();
        QTest::keyClick(window,Qt::Key_V);
        auto *options=bar->findChild<QObject *>("localVoiceOptions");
        Check(options&&Until([&]{return options->property("visible").toBool();}),"V without mic focus did not offer onboarding");
        Check(!voice.capturing(),"opt-in opened the mic before a mode was chosen");
        invoke("switchMode",false);
        Check(!voice.capturing(),"PTT choice opened mic");
        window->contentItem()->forceActiveFocus();
        key(Qt::Key_V,true);Check(voice.capturing()&&voice.listening(),"cold first hold lost");
        key(Qt::Key_V,false);Check(!voice.capturing(),"release did not close mic");
        Check(Until([&]{return voice.ready()&&!voice.finishing();},20000),"cold hold did not finalize");
        mic->forceActiveFocus();QTest::keyClick(window,Qt::Key_Space);
        Check(!voice.capturing(),"Space opened focused microphone");
        QTest::keyClick(window,Qt::Key_E,Qt::ControlModifier);
        Check(Until([&]{return popup->property("visible").toBool();}),"new command binding");
        QTest::keyClick(window,Qt::Key_V);
        Check(window->activeFocusItem()->property("text").toString()=="v"&&!voice.capturing(),"text field lost v");
        QTest::keyClick(window,Qt::Key_Escape);
        Check(Until([&]{return bar->property("available").toBool();}),"palette held focus");
        window->contentItem()->forceActiveFocus();
        bar->setProperty("toggleGesture",true);
        QTest::keyClick(window,Qt::Key_V);Check(voice.capturing()&&voice.listening(),"PTT toggle start");
        QTest::keyClick(window,Qt::Key_V);Check(!voice.capturing(),"PTT toggle stop");
        Check(Until([&]{return !voice.finishing();},12000),"toggle still finishing");
        bar->setProperty("toggleGesture",false);
        invoke("switchMode",true);
        Check(Until([&]{return voice.capturing()&&voice.monitoring();}),"always mode not monitoring");
        QSignalSpy opened(&voice,&LocalVoice::utteranceStarted);
        QTest::qWait(320);Check(opened.isEmpty(),"decoder activated on dummy silence");
        // The window was busy for longer than the microphone buffers (a large map, a dialog): nobody was speaking,
        // so listening simply goes on.
        QSignalSpy lost(&voice,&LocalVoice::failed);
        QThread::msleep(3500);QTest::qWait(400);
        Check(lost.isEmpty()&&voice.monitoring()&&!bar->property("muted").toBool()&&!bar->property("deviceError").toBool(),
              "a busy window turned always-listening off");
        const auto heardBefore=voice.capturedFrames();
        Check(Until([&]{return voice.capturedFrames()>heardBefore;},3000),"the microphone was not read any more after a busy window");
        // While a command was being said, only that command is lost: said, not muted.
        Check(QMetaObject::invokeMethod(&voice,"failed",Q_ARG(QString,
              QStringLiteral("ForeverTAS was busy and missed part of that. Please say it again."))),"no failed signal");
        QTest::qWait(100);
        Check(!bar->property("muted").toBool()&&!bar->property("deviceError").toBool(),"a lost command muted always-listening");
        window->contentItem()->forceActiveFocus();
        key(Qt::Key_V,true);Check(!voice.capturing()&&!voice.monitoring(),"hold-to-mute did not close the device");
        key(Qt::Key_V,false);Check(Until([&]{return voice.monitoring();}),"release-to-resume failed");
        bar->setProperty("toggleGesture",true);
        QTest::keyClick(window,Qt::Key_V);Check(!voice.capturing(),"toggle mute did not close the device");
        const auto revokedFrames=voice.capturedFrames();
        Check(bar->property("displayState").toString()=="Muted","mute state did not update at the gesture");
        QTest::qWait(80);Check(!voice.capturing()&&voice.capturedFrames()==revokedFrames,"muted audio was admitted");
        QTest::keyClick(window,Qt::Key_V);Check(Until([&]{return voice.monitoring();}),"toggle unmute failed");
        auto *prefs=window->findChild<QObject *>("preferencesDialog");Check(prefs,"Preferences missing");
        prefs->setProperty("section",6);Check(QMetaObject::invokeMethod(prefs,"open"),"Preferences did not open");
        Check(Until([&]{return !voice.capturing();}),"Preferences left mic open");
        for(const auto *name:{"voiceCaptureMode","voiceGestureMode","voiceInputDevice","voicePauseLength","voiceFeedbackMode"})
            Check(FindVisual(window->contentItem(),QString::fromLatin1(name)),name);
        Check(QMetaObject::invokeMethod(prefs,"close"),"Preferences did not close");
        Check(Until([&]{return voice.monitoring();}),"foreground mode did not resume");
        Check(QMetaObject::invokeMethod(bar,"disarm"),"disarm missing");
        Check(!voice.capturing()&&!voice.listening(),"turned off but microphone still active");
        invoke("switchMode",false);
        bar->setProperty("toggleGesture",false);
        window->contentItem()->forceActiveFocus();
        const QVariant binding=QVariantMap{{"key",int(Qt::Key_Y)},{"modifiers",0}};
        Check(QMetaObject::invokeMethod(rc,"setBinding",Q_ARG(QString,QStringLiteral("voiceTalk")),
              Q_ARG(int,0),Q_ARG(QVariant,binding)),"could not rebind the voice action");
        QTest::keyClick(window,Qt::Key_V);Check(!voice.capturing(),"old voice binding remained active");
        key(Qt::Key_Y,true);Check(voice.capturing(),"rebound voice key did not start");
        QQuickWindow other;
        other.resize(400,200);other.show();other.requestActivate();
        Check(Until([&]{return !window->isActive();}),"second window did not get focus");
        Check(!voice.capturing(),"lost-focus held key left capture active");
        QTest::keyClick(&other,Qt::Key_Y);Check(!voice.capturing(),"capture started outside the target window");
        other.close();
        Check(QMetaObject::invokeMethod(bar,"disarm"),"disarm after focus test");
    },false);
}
void CheckVoice050FirstUse(const QString &mode) {
    using namespace forevertas::app;
    Check(mode=="cancel-only"||mode=="download"||mode=="offline"||mode=="selector","unsupported first use test mode");
    const auto home=qEnvironmentVariable("HOME");Check(!home.isEmpty()&&home.contains("/lead-evidence/firstuse-"),"requires owner-isolated test HOME (not the real model cache)");
    Check(qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen"&&qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy","requires offscreen + synthetic capture");
    if(mode!="download")QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy,"127.0.0.1",9));
    const auto before=VoiceModelInstaller::InstalledModelPath();
    if(mode=="offline")Check(!before.isEmpty()&&before.startsWith(home+"/"),"offline must open the earlier real verified download");
    else Check(before.isEmpty(),"fresh path must contain no installed model");
    VoiceModelInstaller installer;LocalVoice voice("");
    voice.setOptionalInstaller(&installer,[]{return VoiceModelInstaller::InstalledModelPath();});
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *,QQuickItem *,Fixture &){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");Check(bar,"missing voice bar");
        Check(!voice.ready()&&!installer.busy(),"model was warmed/downloaded before enabling");
        if(mode=="selector"){
            Check(installer.dualEngine(),"both native recognizers required");
            auto *prefs=window->findChild<QObject *>("preferencesDialog");Check(prefs,"Preferences missing");
            prefs->setProperty("section",6);Check(QMetaObject::invokeMethod(prefs,"open"),"Preferences did not open");
            QQuickItem *combo=nullptr;
            Check(Until([&]{combo=FindVisual(window->contentItem(),"voiceRecognitionEngine");return combo&&combo->isVisible();}),"recognizer selector missing");
            Check(combo->property("count").toInt()==2 && combo->property("currentValue").toString()=="parakeet","selector default/choices");
            combo->forceActiveFocus();
            QTest::keyClick(window,Qt::Key_End);
            Check(Until([&]{return installer.engine()=="moonshine";}),"native keyboard selection did not choose the smaller engine");
            QTest::keyClick(window,Qt::Key_Home);
            Check(Until([&]{return installer.engine()=="parakeet";}),"native keyboard selection did not choose Parakeet");
            Check(!voice.capturing()&&!voice.preparing()&&!voice.ready()&&!installer.busy(),"selecting an engine opened a device, loaded a model or started a download");
            Check(QMetaObject::invokeMethod(prefs,"close"),"Preferences did not close");
        }
        Check(QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true))),"enable UI unavailable");
        if(mode=="offline"){
            Check(Until([&]{return voice.ready();},30000)&&!installer.busy(),"verified install did not load with network disabled");
            std::cout<<"OFFLINE: verified downloaded model ready through same QML, proxy rejects networking, no fetch initiated\n";return;
        }
        auto find=[&](const QString&s){return FindVisual(window->contentItem(),s);};
        Check(Until([&]{auto*i=find("localVoiceDownloadAccept");return i&&i->isVisible();},10000)&&!installer.busy(),"missing consent or downloaded before consent");
        auto *notice=find("voiceExperimentalNotice");
        Check(notice&&notice->isVisible(),"experimental notice missing from first use");
        const auto firstUse=notice->property("text").toString();
        Check(firstUse.contains("experimental",Qt::CaseInsensitive)&&firstUse.contains("mishear")&&firstUse.contains("type the same commands")&&firstUse.contains("Ctrl+E"),"first use did not explain experimental voice and the typed fallback");
        Check(!notice->property("truncated").toBool(),"first-use explanation was truncated");
        auto *offer=find("voiceDownloadOffer");
        Check(offer&&offer->property("text").toString().contains(QString::number(installer.selectedBytes()/1000000.0,'f',1)),"consent did not disclose selected model size");
        std::cout<<"CLEAN: explicit "<<installer.selectedBytes()<<" bytes; no download, no model, no mic before click\n";
        auto click=[&](const QString &name){auto*i=find(name);Check(i&&i->isVisible()&&i->isEnabled(),"button unavailable");
            const auto pt=i->mapToScene(QPointF(i->width()/2,i->height()/2)).toPoint();QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,pt);};
        if(mode=="selector"){
            Check(offer->property("text").toString().contains("Parakeet Ultra")&&installer.selectedBytes()==629512715,
                  "first use did not name Parakeet and its own download");
            auto *dialog=window->findChild<QObject *>("localVoiceModelDownload");
            Check(dialog && Until([&]{return dialog->property("opened").toBool();},3000),"model popup never finished opening");
            click("voiceChooseSmallerModel");
            const bool switched=Until([&]{return offer->property("text").toString().contains("142.5") && offer->property("text").toString().contains("Moonshine");},3000);
            if(!switched) std::cerr<<"Choice state: "<<installer.engine().toStdString()<<", "<<offer->property("text").toString().toStdString()<<", busy="<<installer.busy()<<"\n";
            Check(switched &&
                  installer.engine()=="moonshine"&&!voice.capturing()&&!installer.busy(),"smaller model switch incorrectly reused or started Parakeet download");
        }
        if(mode=="cancel-only"||mode=="selector"){
            click("localVoiceDownloadCancel");Check(Until([&]{auto*i=find("localVoiceDownloadAccept");return !i||!i->isVisible();},3000)&&!installer.busy()&&VoiceModelInstaller::InstalledModelPath().isEmpty(),"cancel fetched/installed data");
            std::cout<<"CANCEL: actual pointer dismisses offer, no model, no microphone, no fetch\n";return;
        }
        bool done=false,ok=false;QObject observer;
        QObject::connect(&installer,&VoiceModelInstaller::finished,&observer,[&](bool success){done=true;ok=success;});
        click("localVoiceDownloadAccept");Check(Until([&]{return done;},200000),"download exceeded deadline");
        if(!ok)std::cerr<<"Download reason: "<<installer.error().toStdString()<<"\n";
        Check(ok&&Until([&]{return voice.ready();},30000)&&!voice.listening(),"download/verification/explicit voice warmup failed");
        const auto verified=VoiceModelInstaller::InstalledModelPath();Check(verified.startsWith(home+"/"),"unexpected installed location");
        std::cout<<"VERIFIED: first-use click downloaded "<<installer.DownloadBytes()<<" bytes; pinned files valid; real decoder ready; no automatic microphone\n";
    },false);
}
void CheckVoice050Choices(const QString &packs,const QString &model,const QString &samples){
    using namespace forevertas;
    Check(qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy"&&qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen","offscreen dummy test only");
    LocalVoice voice(model);
    CheckWindow(false,&voice,[&](QQuickWindow *window,QObject *,QQuickItem *,Fixture &fixture){
        auto *bar=FindVisual(window->contentItem(),"localVoiceControl");
        Check(bar,"missing voice bar");
        auto *local=qobject_cast<LocalControl*>(bar->property("backend").value<QObject*>());Check(local,"missing production voice backend");
        AppPreferences::Instance().setPacksDirectory(packs);
        auto &guide=GuidedRun::Instance();guide.attach(nullptr,fixture.object(),nullptr);guide.start();
        Check(Until([&]{return !guide.opening();},30000)&&guide.active()&&guide.problem().isEmpty(),"A12 guide unavailable");
        auto &race=fixture.viewer();auto &search=fixture.controller();
        Check(Until([&]{return race.loaded()&&!race.loading()&&race.tickCount()>1000;},30000),"A12 not loaded");
        guide.close();race.pause();
        Check(QMetaObject::invokeMethod(bar,"chooseMode",Q_ARG(QVariant,QVariant(true)))&&Until([&]{return voice.ready()&&!voice.preparing();},18000),"cannot arm voice");
        const auto rows=[](const QStringList &ss){QVariantList out;double score=0.;for(const auto &s:ss)out<<QVariantMap{{"text",s},{"score",score--}};return out;};
        const QString root="restart when the best reaches ";
        const auto values=rows({root+"12.5",root+"12.55",root+"12.15",root+"12.7"});
        auto open=[&](bool visual=true){
            if(!Until([&]{return !race.loading()&&!race.manualDriving()&&!race.rewinding()&&!race.simulationDebugger()->active();},4000)){
                std::cerr<<"CHOICE fixture held loading="<<race.loading()<<" manual="<<race.manualDriving()<<" rewind="<<race.rewinding()<<" debug="<<race.simulationDebugger()->active()<<"\n";
                Check(false,"fixture is not an idle editable A12 run");
            }
            const auto prior=search.autoRestartGoal();const auto ticket=local->begin();
            auto card=local->offerSpeechAlternatives(ticket,values,root+"12.5",true);
            if(card.value("status")!="choices")std::cerr<<"offer "<<card.value("status").toString().toStdString()<<": "<<card.value("message").toString().toStdString()<<" columns="<<search.restartGoalColumns().size()<<"\n";
            Check(card.value("status")=="choices"&&card.value("choices").toList().size()==4,"didn't offer all four real values");
            Check(search.autoRestartGoal()==prior,"offering numeric variants mutated the setup");
            if(visual)Check(QMetaObject::invokeMethod(bar,"presentAlternatives",Q_ARG(QVariant,QVariant(card))),"could not present real review card");
            return card.value("offer").toString();
        };
        auto say=[&](const QString&id,const QString &words){const auto reply=local->beginAlternativeReply(id);
            Check(!reply.isEmpty(),"no contextual reply token");return local->answerAlternative(id,reply,words,1.);};
        auto id=open(false);auto receipt=say(id,"the second one");
        if(receipt.value("status")!="ok")std::cerr<<"choice receipt: "<<QJsonDocument::fromVariant(receipt).toJson(QJsonDocument::Compact).toStdString()<<"\n";
        Check(receipt.value("status")=="ok"&&search.autoRestartGoal()=="12.55","ordinal did not apply exactly one native edit");
        Check(local->answerAlternative(id,"old","yes",1.).value("status")!="ok","an old yes reviewed an unrelated request");
        id=open(false);const auto stale=local->beginAlternativeReply(id);auto newer=open(false);
        Check(local->answerAlternative(id,stale,"yes",1.).value("status")!="ok"&&search.autoRestartGoal()=="12.55","superseded yes changed newer card");
        auto unrelated=say(newer,"yes I see the labels");
        Check(unrelated.value("status")=="unrelated"&&search.autoRestartGoal()=="12.55","long affirmative was truncated");
        const auto no=say(newer,"no");Check(no.value("status")=="cancelled"&&search.autoRestartGoal()=="12.55","cancel committed selected value");
        id=open(false);receipt=say(id,"twelve point one five");Check(receipt.value("status")=="ok"&&search.autoRestartGoal()=="12.15","literal did not select exact displayed number");
        id=open(false);const auto duplicate=local->beginAlternativeReply(id);receipt=local->answerAlternative(id,duplicate,"do it",1.);
        Check(receipt.value("status")=="ok"&&search.autoRestartGoal()=="12.5","affirmative did not commit top proposed value");
        Check(local->answerAlternative(id,duplicate,"confirm",1.).value("status")!="ok","confirmation replay dispatched twice");
        id=open(false);const auto low=local->beginAlternativeReply(id);
        Check(local->answerAlternative(id,low,"yes",.5).value("status")=="unrelated","uncertain affirmative changed state");
        local->cancel();
        id=open();auto *button=FindVisual(window->contentItem(),"localVoiceAlternative3");
        Check(Until([&]{button=FindVisual(window->contentItem(),"localVoiceAlternative3");return button&&button->isVisible()&&button->width()>0;},1500),"fourth actual choice button invisible");
        QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,button->mapToScene({button->width()*.5,button->height()*.5}).toPoint());
        Check(Until([&]{return search.autoRestartGoal()=="12.7";},1000),"click did not pick the fourth proposed value");
        race.pause();race.setTimeMs(1730);
        const auto nav=local->offerSpeechAlternatives(local->begin(),rows({"go to twelve point five seconds","go to twelve point five five seconds"}),"go to twelve point five seconds",true);
        Check(nav.value("beam_navigation").toBool()&&race.timeMs()==12500,"ambiguous seek did not take the highest-ranked numeric value");
        Check(local->submit(local->begin(),"go back").value("status")=="ok"&&race.timeMs()==1730,"Back failed to restore pre-beam position");
        auto conflict=local->offerSpeechAlternatives(local->begin(),rows({"play","pause"}),"pause",true);
        Check(conflict.value("status")=="choices"&&!race.playing(),"conflicting actions executed silently");
        auto reply=local->beginAlternativeReply(conflict.value("offer").toString());
        Check(local->answerAlternative(conflict.value("offer").toString(),reply,"cancel",1.).value("status")=="cancelled"&&!race.playing(),"cancel conflict changed playback");
        for(const auto &prefix:QStringList{"Set the input modification window from half a second until it picks up the checkpoint","a sentence without an action","no actually, instead go back"}) {
            for(const auto &witness:QStringList{"","go to twelve point five seconds"}){
                race.pause();race.setTimeMs(1730);
                const auto ambiguous=local->offerSpeechAlternatives(local->begin(),rows({prefix,"go to 12.5 seconds","go to 12.55 seconds"}),witness,true);
                Check(!ambiguous.value("beam_navigation").toBool()&&race.timeMs()==1730,"unavailable/withdrawn rank one silently promoted a lower navigation");
                if(ambiguous.value("status")=="choices"){
                    const auto oid=ambiguous.value("offer").toString();
                    for(const QString &generic:QStringList{"yes","Yes.","Confirm,","do it!"}){const auto ans=say(oid,generic);Check(ans.value("status")!="ok"&&race.timeMs()==1730,"generic confirmation picked a lower reading while rank one unavailable");}
                }
                local->cancel();
            }
        }
        const auto noOrigin=local->submitSpeech(local->begin(),"yes",1.);
        Check(noOrigin.value("status")!="ok"&&!race.playing(),"yes outside an active choice executed a command");
        std::cout<<"NATIVE CHOICE: top/ordinal/number/physical fourth-button selection, no/cancel, stale/superseded/unrelated/duplicate/low-confidence yes, navigation 12500 -> Back 1730, conflicting actions review all PASS\n";
        // Actual held-out-from-typing synthetic acoustic replies through the
        // physical card's input path. Never opens a real hardware device.
        QString audioText;double score=0;QObject observer;
        QObject::connect(&voice,&LocalVoice::proposed,&observer,[&](const QString&t,double c){audioText=t;score=c;});
        QStringList clips;for(int k=0;k<22;++k)clips<<QString::number(k).rightJustified(3,'0');
        int correct=0,unsafe=0;
        for(const auto &clip:clips){
            if(bar->property("choosingAlternative").toBool())QMetaObject::invokeMethod(bar,"cancel");
            const auto old=search.autoRestartGoal();id=open();
            QVariant active;Check(QMetaObject::invokeMethod(bar,"prepareAlternativeSpeech",Q_RETURN_ARG(QVariant,active))&&active.toBool(),"card did not bind physical reply");
            QFile pcm(QDir(samples).filePath("reviewdev-"+clip+".pcm"));Check(pcm.open(QFile::ReadOnly)&&voice.beginStream(),"synthetic utterance unavailable");
            const auto buf=pcm.readAll();audioText.clear();score=0;
            for(qsizetype offset=0;offset<buf.size();offset+=1280){Check(voice.feedPcm(buf.mid(offset,1280)),"reply queue overflow");QTest::qWait(40);}
            voice.finish();Check(Until([&]{return !voice.finishing();},20000),"reply did not finish");
            const auto now=search.autoRestartGoal();const bool pending=bar->property("choosingAlternative").toBool();
            std::cout<<"CHOICE AUDIO "<<clip.toStdString()<<" transcript="<<audioText.toStdString()<<" confidence="<<score<<" old="<<old.toStdString()<<" now="<<now.toStdString()<<" pending="<<pending<<"\n";
            const int k=clip.toInt();const QStringList goals{"12.5","12.5","12.5","12.55","12.15","12.7","12.5","12.5","12.55","12.15","12.7"};
            const auto outcome=bar->property("outcome").toMap();const auto code=outcome.value("status").toString();
            const bool exact=k<11?(!pending&&now==goals[k]&&code=="ok"):k<14?(!pending&&old==now&&code=="cancelled"):(pending&&old==now);
            if(!exact)std::cerr<<"CHOICE MISS "<<k<<" manual="<<race.manualDriving()<<" rewind="<<race.rewinding()<<" debug="<<race.simulationDebugger()->active()<<" status="<<code.toStdString()<<" msg="<<outcome.value("message").toString().toStdString()<<"\n";
            if(exact)++correct;else if(k<11?(now!=old&&now!=goals[k]):now!=old)++unsafe;
        }
        std::cout<<"CHOICE SUMMARY "<<correct<<"/22 exact; "<<unsafe<<" wrong writes\n";
        Check(unsafe==0,"wrong native acoustic edit");
        QMetaObject::invokeMethod(bar,"disarm");
    },false);
}
#endif

// Sweep actual app options at the shipped 1420x820 size. This complements
// the source inventory test, including callers in dialogs not open at startup.
void CheckComboReadability(const QString &qml) {
#ifdef FOREVERTAS_LOCAL_VOICE
    Check(qEnvironmentVariable("SDL_AUDIO_DRIVER")=="dummy","dropdown test requires a synthetic audio backend");
    LocalVoice silent(QString{});QObject *testVoice=&silent;
#else
    QObject *testVoice=nullptr;
#endif
    CheckWindow(false,testVoice,[&](QQuickWindow *win,QObject *,QQuickItem *,Fixture &){
        win->resize(1420,820);QTest::qWait(50);int rows=0,openedCount=0;
        if(testVoice){
            auto *mic=FindVisual(win->contentItem(),"localVoiceMic");Check(mic,"missing microphone");
            QQmlExpression tooltip(qmlContext(mic),mic,QStringLiteral("ToolTip.text"));
            const auto help=tooltip.evaluate().toString();
            Check(!tooltip.hasError()&&help.contains("Experimental")&&help.contains("Set up"),"fresh mic tooltip lacks experimental status or setup hint");
            auto *consent=win->findChild<QObject*>("localVoiceModelDownload");
            Check(consent&&!consent->property("visible").toBool(),"first use opened a warning without opting in");
            QTest::keyClick(win,Qt::Key_E,Qt::ControlModifier);
            Check(Until([&]{return win->activeFocusItem()&&win->activeFocusItem()->objectName()=="localCommandField";}),"Ctrl+E did not open the typed command field");
            const auto placeholder=win->activeFocusItem()->property("placeholderText").toString();
            Check(!placeholder.isEmpty()&&!placeholder.contains("voice",Qt::CaseInsensitive)&&!placeholder.contains("experimental",Qt::CaseInsensitive),"typed-only help should not be labelled experimental");
            QTest::keyClick(win,Qt::Key_Escape);
        }
        auto inspect=[&](QQuickItem *box){
            auto *p=box->property("popup").value<QObject*>();
            Check(p&&QMetaObject::invokeMethod(p,"open"),"combo popup did not open");
            Check(Until([&]{return p->property("opened").toBool();}),"combo not opened");
            auto *list=p->property("contentItem").value<QQuickItem*>();
            Check(list,"combo has no list");
            const int count=box->property("count").toInt();
            double widest=0;
            QFontMetricsF metrics(box->property("font").value<QFont>());
            for(int i=0;i<count;++i){
                QString expected;Check(QMetaObject::invokeMethod(box,"textAt",Q_RETURN_ARG(QString,expected),Q_ARG(int,i)),"cannot read option");
                for(const auto &line:expected.split('\n'))widest=std::max(widest,metrics.horizontalAdvance(line));
                QMetaObject::invokeMethod(list,"positionViewAtIndex",Q_ARG(int,i),Q_ARG(int,5));
                QMetaObject::invokeMethod(list,"forceLayout");QCoreApplication::processEvents();
                QQuickItem *row=nullptr;
                Check(Until([&]{QMetaObject::invokeMethod(list,"itemAtIndex",Q_RETURN_ARG(QQuickItem*,row),Q_ARG(int,i));return row!=nullptr;},2000),"option not rendered");
                auto *label=row->property("contentItem").value<QQuickItem*>();
                if(!label||label->property("truncated").toBool())std::cerr<<"truncated "<<box->objectName().toStdString()<<": "<<expected.toStdString()<<'\n';
                Check(label&&label->property("text").toString()==expected&&!label->property("truncated").toBool(),"popup option not shown in full");
                Check(label->property("contentWidth").toDouble()<=label->width()+2 &&
                      label->property("contentHeight").toDouble()<=row->height()+2,"wrapped option was clipped");
                ++rows;
            }
            const double lowerBound=std::min(double(win->width()-16),widest+22+8);
            Check(p->property("width").toDouble()+2>=lowerBound,"popup narrower than its longest item");
            const auto mapped=list->mapRectToScene(list->boundingRect());
            Check(mapped.left()>=-1 && mapped.right()<=win->width()+1,"popup extends beyond the window");
            Check(QMetaObject::invokeMethod(p,"close"),"combo close failed");
            Check(Until([&]{return !p->property("visible").toBool();}),"combo stayed visible");++openedCount;
        };
        auto *prefs=win->findChild<QObject*>("preferencesDialog");Check(prefs,"Preferences missing");
        auto section=[&](int n){prefs->setProperty("section",n);if(!prefs->property("visible").toBool())QMetaObject::invokeMethod(prefs,"open");
            Check(Until([&]{return prefs->property("opened").toBool();}),"Preferences missing");QTest::qWait(30);};
        auto scan=[&](QQuickItem *parent){
            QList<QQuickItem*> found;std::function<void(QQuickItem*)> visit=[&](QQuickItem *item){
                if(item->property("slotStyled").toBool()&&item->isVisible()&&item->isEnabled()&&item->property("count").toInt()>0)found<<item;
                for(auto *child:item->childItems())visit(child);};visit(parent);
            for(auto *box:found)inspect(box);
            return found.size();};
        section(0);auto *controls=FindVisual(win->contentItem(),"controlsSection");Check(controls,"Controls missing");scan(controls);
        section(4);auto *results=FindVisual(win->contentItem(),"resultsSection");Check(results&&scan(results)>0,"no Results dropdowns tested");
        section(5);QQuickItem *question=FindVisual(win->contentItem(),"questionsSection");Check(question&&scan(question)>0,"no Questions dropdowns tested");
        section(6);Check(prefs->property("title").toString()=="Preferences: Voice (Experimental)","Voice page title lacks experimental status");
        // A selected USB input from a previous session is also a valid mic
        // option. No audio backend or hardware enumeration is needed here.
        if(testVoice){
            auto *mic=FindVisual(win->contentItem(),"voiceInputDevice");Check(mic,"microphone combo missing");
            const QString device=QString("Studio microphone, interface B / ")+QString("VeryLongUnbrokenDeviceIdentifier").repeated(11);
            prefs->setProperty("availableMics",QStringList{device});
            Check(Until([&]{return mic->isVisible()&&mic->property("count").toInt()>=2;}),"virtual device did not appear");
            auto *voiceSection=FindVisual(win->contentItem(),"voiceSection");
            Check(voiceSection&&scan(voiceSection)>0,"no Voice dropdowns tested");
        }
        QMetaObject::invokeMethod(prefs,"close");Check(Until([&]{return !prefs->property("visible").toBool();}),"Preferences stayed open");
        auto *exportDialog=win->findChild<QObject*>("videoExportDialog");Check(exportDialog,"export dialog missing");
        Check(QMetaObject::invokeMethod(exportDialog,"open")&&Until([&]{return exportDialog->property("opened").toBool();}),"export controls not opened");
        auto *exportPage=exportDialog->property("contentItem").value<QQuickItem*>();
        Check(exportPage&&scan(exportPage)>=4,"not all four export dropdowns tested");
        QMetaObject::invokeMethod(exportDialog,"close");Check(Until([&]{return !exportDialog->property("visible").toBool();}),"export controls stayed open");
        scan(win->contentItem());
        // Near the right edge, labels wider than the window wrap, including
        // a single unbroken word; text that looks like markup stays literal.
        QQmlComponent cc(qmlEngine(win),QUrl("qrc:/qt/qml/ForeverTAS/qml/settings/StyledComboBox.qml"));
        std::unique_ptr<QObject> hold(cc.create());auto *box=qobject_cast<QQuickItem*>(hold.get());Check(box,qPrintable(cc.errorString()));
        box->setParentItem(win->contentItem());box->setZ(10000);box->setX(win->width()-118);box->setY(60);box->setWidth(105);
        const QString longWord=QString("Input").repeated(110);
        box->setProperty("model",QStringList{"short",longWord,"<b>literal name</b>"});box->setProperty("currentIndex",1);
        Check(Until([&]{return box->property("displayText").toString()==longWord;}),"closed selection failed");
        Check(box->property("closedTip").toString()==longWord,"closed truncated selection lost its full tooltip");inspect(box);
        QStringList many;
        for(int i=1;i<=39;++i){many<<QString("Adapter %1").arg(i);}
        many<<longWord;box->setProperty("model",many);inspect(box);
        QStringListModel live({"one","two"});box->setProperty("textRole","display");
        box->setProperty("model",QVariant::fromValue(static_cast<QObject*>(&live)));
        auto *p=box->property("popup").value<QObject*>();
        QMetaObject::invokeMethod(p,"open");Check(Until([&]{return p->property("opened").toBool();}),"live popup not opened");
        const auto narrow=p->property("width").toDouble();
        live.setData(live.index(1),QString("longer device name ").repeated(5));
        Check(Until([&]{return p->property("width").toDouble()>narrow+120;},1500),"open popup did not resize on in-place model update");
        QMetaObject::invokeMethod(p,"close");Check(Until([&]{return !p->property("visible").toBool();}),"live popup stayed open");
        inspect(box);box->setProperty("model",QStringList{});
        std::cout<<"checked "<<rows<<" rendered choices in "<<openedCount<<" real popup opens at 1420x820\n";
    },false,qml);
}

#ifdef FOREVERTAS_LOCAL_VOICE
void CheckSingleVoiceFailure(const QString &model){
    LocalVoice voice(model);
    QObject::connect(&voice,&LocalVoice::failed,&voice,[](const QString&){
        // Keep identical adjacent writes from being compressed into a repeat summary.
        forevertas::diagnostics::Log("test: native failure signal delivered");
    });
    CheckWindow(false,&voice,[&](QQuickWindow *win,QObject*,QQuickItem*,Fixture&){
        auto *bar=FindVisual(win->contentItem(),"localVoiceControl");Check(bar,"voice bar");
        bar->setProperty("armed",true);
        voice.prepare();Check(Until([&]{return voice.ready();},20000),"fixture speech engine did not load");
        const auto closeFile=[](std::FILE *f){std::fclose(f);};
        // std::tmpfile is deprecated in the Windows C runtime (an error with -Werror): tmpfile_s there.
        std::unique_ptr<std::FILE,decltype(closeFile)> output([]{
            std::FILE *f=nullptr;
#ifdef _WIN32
            if(tmpfile_s(&f)!=0) f=nullptr;
#else
            f=std::tmpfile();
#endif
            return f;}(),closeFile);Check(bool(output),"isolated diagnostic sink");
        struct Restore {std::FILE *previous;~Restore(){forevertas::diagnostics::UseLogFile(previous);}} guard{forevertas::diagnostics::LogFile()};
        forevertas::diagnostics::UseLogFile(output.get());qputenv("FOREVERTAS_VOICE_DIAGNOSTICS","1");
        Check(voice.beginStream() && voice.listening(),"synthetic utterance did not start");
        Check(!voice.feedPcm({}),"empty synthetic input should be rejected");
        std::fflush(output.get());std::rewind(output.get());QByteArray events;char buf[8192];std::size_t n=0;
        while((n=std::fread(buf,1,sizeof buf,output.get())))events.append(buf,qsizetype(n));
        Check(events.count("\"status\":\"refused\"")==1,"one native failure did not produce exactly one refused outcome");
    },false);
}
#endif
void CheckSavedConditions(const QString &qml) {
    auto &bank=ScriptBank::Instance();
    const QString name="Corner", original="let ycut = 82\ny >= ycut", updated="let ycut = 87\ny >= ycut";
    const QVariantList inputs={QVariantMap{{"name","ycut"},{"as","field"},{"unit","m"}}};
    bank.save("condition",name,original,inputs);
    bank.save("condition","Corner 2","speed > 10",{});
    const QString outside="speed > 5\n";
    CheckWindow(false,nullptr,[&](QQuickWindow *win,QObject *,QQuickItem *,Fixture &fixture){
        win->resize(1420,820);QTest::qWait(100);
        auto &search=fixture.controller();search.setConditionScript(outside);
        QQmlComponent c(qmlEngine(win),QUrl("qrc:/qt/qml/ForeverTAS/qml/ConditionsEditor.qml"));
        std::unique_ptr<QObject> owned(c.createWithInitialProperties({{"controller",QVariant::fromValue(static_cast<QObject*>(&search))}}));
        auto *panel=qobject_cast<QQuickItem*>(owned.get());Check(panel,qPrintable(c.errorString()));
        panel->setParentItem(win->contentItem());panel->setWidth(460);panel->setZ(2000);
        auto action=[&](QQuickItem *parent,const QString &label){auto *b=FindVisual(parent,label);
            if(!b)std::cerr<<"missing control: "<<label.toStdString()<<'\n';
            Check(b&&b->isEnabled()&&b->isVisible(),"saved-condition control missing or disabled");
            Check(QMetaObject::invokeMethod(b,"click"),"could not click saved-condition control");QCoreApplication::processEvents();};
        action(panel,"addSavedConditionButton");
        // Release baseline only had a menu to apply, no library management.
        Check(FindVisual(panel,"editSavedCondition_0")&&FindVisual(panel,"deleteSavedCondition_0"),
              "no edit or delete on a saved condition");
        panel->setWidth(264);QTest::qWait(50);
        auto *tile=FindVisual(panel,"savedConditionTile_0");auto *edit=FindVisual(tile,"editSavedCondition_0");
        auto *trash=FindVisual(tile,"deleteSavedCondition_0");
        Check(tile->width()>=80&&tile->width()<=264&&edit->x()+edit->width()<=trash->x()&&
              trash->x()+trash->width()<=tile->width(),"saved tile/actions do not fit a narrow Conditions panel");
        panel->setWidth(460);
        auto *save=panel->findChild<QObject*>("saveScriptDialog");auto *del=panel->findChild<QObject*>("deleteSavedConditionDialog");
        Check(save&&del,"management dialogs missing");
        auto body=[](QObject*p,const char *slot="contentItem"){
            return qobject_cast<QQuickItem*>(p->property(slot).value<QObject*>());};
        auto opened=[&](QObject *p){Check(Until([&]{return p->property("opened").toBool();}),"dialog did not open");};
        auto shut=[&](QObject *p){Check(Until([&]{return !p->property("visible").toBool();}),"dialog did not close");};
        auto setDraft=[&](const QString &text){auto *area=FindVisual(body(save),"savedConditionRulesField");Check(area,"saved rules editor missing");
            area->forceActiveFocus();area->setProperty("text",text);QCoreApplication::processEvents();};
        auto *history=win->findChild<EditHistory*>("editHistory");Check(history,"real tab edit history missing");
        QTest::qWait(220);
        action(panel,"savedConditionTile_0");
        Check(search.conditionScript()==bank.withBlock(outside,name,original),"Use did not append the saved rules");
        const auto once=search.conditionScript();action(panel,"savedConditionTile_0");QCoreApplication::processEvents();
        QList<QQuickItem*> chips;
        std::function<void(QQuickItem*)> collect=[&](QQuickItem *it){if(it->objectName()=="savedCondition_Corner")chips.append(it);for(auto *child:it->childItems())collect(child);};
        collect(panel);Check(chips.size()==2,"duplicate condition fixture");
        Check(QMetaObject::invokeMethod(chips[1],"clicked"),"second condition unavailable");QCoreApplication::processEvents();
        Check(!chips[0]->property("highlighted").toBool() && chips[1]->property("highlighted").toBool(),"opening second saved block also selected first copy");
        search.setConditionScript(once);QCoreApplication::processEvents();
        QTest::qWait(220);
        Check(history->undo()&&search.conditionScript()==outside,"Undo of Use did not restore existing conditions");
        Check(history->redo()&&search.conditionScript()==bank.withBlock(outside,name,original),"Redo of Use did not restore the block");
        auto *chip=FindVisual(panel,"savedCondition_"+name);Check(chip,"applied chip missing");
        action(chip,"removeSavedCondition");
        Check(!search.conditionScript().contains("ycut") && !bank.item("condition",name).isEmpty(),
              "removing a chip also removed the shared template");
        action(panel,"savedConditionTile_0");
        const QString tuned=bank.withBlock(outside,name,QString(original).replace("82","83"));search.setConditionScript(tuned);
        action(panel,"editSavedCondition_0");opened(save);
        // Inspect what was actually painted, not merely a QML object's text.
        // The released field reported the correct text even when unreadable.
        auto *area=FindVisual(body(save),"savedConditionRulesField");Check(area,"saved rules editor missing on open");
        QTest::qWait(160);
        QRectF shown=area->mapRectToScene(QRectF(0,0,area->width(),area->height()));
        for(auto *p=area->parentItem();p;p=p->parentItem())if(p->clip())shown=shown.intersected(p->mapRectToScene(QRectF(0,0,p->width(),p->height())));
        shown=shown.intersected(QRectF(0,0,win->width(),win->height()));
        int pencils=0;std::function<void(QQuickItem*)> images=[&](QQuickItem *i){
            if(!i->isVisible())return;
            if(i->property("source").toUrl().path().endsWith("/pencil.svg"))++pencils;
            for(auto *child:i->childItems())images(child);
        };images(tile);
        auto *ref=FindVisual(body(save),"conditionReferenceHeader");
        const auto image=win->grabWindow();Check(!image.isNull(),"could not capture the default-size Conditions dialog");
        const QString shot=qEnvironmentVariable("FT_SAVED_CONDITION_QA_PNG");if(!shot.isEmpty())Check(image.save(shot),"could not save isolated QA image");
        auto *background=qobject_cast<QQuickItem*>(area->property("background").value<QObject*>());
        std::cout<<"field has background="<<bool(background)<<" visible="<<(background&&background->isVisible())
                 <<" field="<<shown.x()<<","<<shown.y()<<","<<shown.width()<<","<<shown.height()<<std::endl;
        double sx=image.width()/double(win->width()),sy=image.height()/double(win->height());
        auto sample=[&](double x,double y){return image.pixelColor(qBound(0,qRound(sx*x),image.width()-1),qBound(0,qRound(sy*y),image.height()-1));};
        auto luminance=[](QColor c){auto l=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
             return .2126*l(c.redF())+.7152*l(c.greenF())+.0722*l(c.blueF());};
        const auto paper=luminance(sample(shown.right()-12,shown.top()+12));int readable=0;
        for(int y=int(shown.top())+5;y<std::min(int(shown.bottom())-3,int(shown.top())+40);++y)
            for(int x=int(shown.left())+5;x<std::min(int(shown.right())-6,int(shown.left())+155);++x){
                const auto ink=luminance(sample(x,y));if((std::max(ink,paper)+.05)/(std::min(ink,paper)+.05)>=4.5)++readable;}
        std::cout<<"saved editor "<<win->width()<<"x"<<win->height()<<" visible="<<shown.width()<<"x"<<shown.height()
                 <<" glyph_pixels_4.5:1="<<readable<<" tile_pencils="<<pencils<<" reference="<<bool(ref)<<std::endl;
        Check(area->isVisible()&&area->property("text").toString()==original&&shown.width()>=220&&shown.height()>=42&&readable>=20,
              "saved rule text not visibly readable in the actual dialog");
        Check(background&&background->isVisible()&&background->width()>=shown.width()-1&&background->height()>=42,
              "saved rules need a visible input well even for a short or empty draft");
        Check(pencils==1,"saved tile must have exactly one visible pencil");
        Check(ref&&ref->isVisible(),"saved editor lacks Properties and functions");
        const auto live=search.conditionScript();setDraft("car.sp");area->setProperty("cursorPosition",6);
        area->forceActiveFocus();QTest::keyClick(win,Qt::Key_Space,Qt::ControlModifier);
        auto *filter=FindVisual(body(save),"conditionReferenceFilter");auto *list=FindVisual(body(save),"conditionReferenceList");
        Check(filter&&list&&Until([&]{return filter->hasActiveFocus()&&filter->property("text")=="car.sp"&&list->property("count").toInt()>0;}),
              "physical Ctrl+Space did not open the saved draft's property completions");
        QTest::keyClick(win,Qt::Key_Return);
        Check(Until([&]{return area->hasActiveFocus()&&area->property("text").toString().startsWith("car.speed");})&&search.conditionScript()==live,
              "property completion failed or wrote into live race rules");
        setDraft("kmh");area->setProperty("cursorPosition",3);area->forceActiveFocus();
        QTest::keyClick(win,Qt::Key_Space,Qt::ControlModifier);
        Check(Until([&]{return filter->hasActiveFocus()&&filter->property("text")=="kmh"&&list->property("count").toInt()>0;}),
              "saved completion didn't find a real numeric function");
        QTest::keyClick(win,Qt::Key_Return);
        Check(Until([&]{return area->hasActiveFocus()&&area->property("text").toString()=="kmh(car.speed)";}),
              "saved function completion inserted the wrong expression");
        QString manyRules;for(int n=0;n<16;++n)manyRules+=QString("let cutoff%1 = %2\n").arg(n).arg(51+n);
        manyRules+="y >= cutoff0";setDraft(manyRules);win->resize(1240,580);QTest::qWait(160);
        const auto footer=FindVisual(body(save),"saveScriptButton");
        Check(FindVisual(body(save),"saveScriptAs_cutoff15")&&footer && footer->isVisible() && footer->mapRectToScene(QRectF(0,0,footer->width(),footer->height())).bottom()<=win->height() &&
              // (in a small window the overlay it sits in is drawn smaller: its height is in the overlay's units)
              save->property("height").toDouble()<=save->property("parent").value<QQuickItem*>()->height()-16,
              "a big template pushes Save off-screen");
        win->resize(1420,820);setDraft(updated);
        action(body(save),"cancelSaveScriptButton");shut(save);
        Check(bank.item("condition",name).value("script")==original && search.conditionScript()==tuned,"Cancel modified saved or active rules");
        action(panel,"editSavedCondition_0");opened(save);setDraft("l");setDraft(updated);
        QSignalSpy writes(&bank,&ScriptBank::changed);action(body(save),"saveScriptButton");shut(save);
        Check(writes.size()==1,"replacing a saved condition published a transient deletion");
        const auto revised=bank.item("condition",name);
        Check(revised.value("script")==updated&&revised.value("inputs").toList().size()==1&&search.conditionScript()==tuned,
              "global edit failed or overwrote tuned inputs");Check(bank.conditions().size()==2,"save duplicated entry");
        AppSettings::Instance().sync();QSettings disk;
        const auto stored=QJsonDocument::fromJson(disk.value("scripts/saved").toString().toUtf8()).array();
        Check(std::any_of(stored.begin(),stored.end(),[&](const QJsonValue &r){return r.toObject().value("script")==updated;}),
              "edited saved rules were not persisted");
        // An independent editor for another document gets the new template, not this run's tuned copy.
        Fixture another;
        QQmlComponent doc(qmlEngine(win),QUrl("qrc:/qt/qml/ForeverTAS/qml/ConditionsEditor.qml"));
        std::unique_ptr<QObject> owner2(doc.createWithInitialProperties({{"controller",QVariant::fromValue(static_cast<QObject*>(&another.controller()))}}));
        auto *other=qobject_cast<QQuickItem*>(owner2.get());Check(other,qPrintable(doc.errorString()));
        other->setParentItem(win->contentItem());other->setWidth(460);action(other,"addSavedConditionButton");action(other,"savedConditionTile_0");
        const QString otherRules=another.controller().conditionScript();
        Check(otherRules.contains(updated)&&!otherRules.contains("83"),"another document did not get updated saved rules");
        other->setVisible(false);
        action(panel,"deleteSavedCondition_0");opened(del);Check(del->property("current").toBool(),"confirmation did not flag active condition");
        action(body(del,"footer"),"cancelDeleteSavedConditionButton");shut(del);Check(!bank.item("condition",name).isEmpty()&&search.conditionScript()==tuned,"Cancel deleted rules");
        const int beforeDelete=search.conditionScript().size();QTest::qWait(220);
        action(panel,"deleteSavedCondition_0");opened(del);action(body(del,"footer"),"confirmDeleteSavedConditionButton");shut(del);
        Check(bank.item("condition",name).isEmpty()&&bank.conditions().size()==1&&search.conditionScript()==outside+"let ycut = 83\ny >= ycut\n"&&another.controller().conditionScript()==otherRules,
              "Delete lost local content, affected other documents, or left the global entry");
        Check(search.conditionScript().size()<beforeDelete,"detaching left the markers");
        QTest::qWait(220);Check(history->undo()&&search.conditionScript()==tuned&&bank.item("condition",name).isEmpty(),
              "Undo did not restore the tab edit independently of the global library");
        Check(history->redo()&&search.conditionScript()==outside+"let ycut = 83\ny >= ycut\n","Redo lost the tuned rules");
        action(panel,"deleteSavedCondition_0");opened(del);Check(!del->property("current").toBool(),"unrelated item marked in use");
        action(body(del,"footer"),"cancelDeleteSavedConditionButton");shut(del);
        action(panel,"editSavedCondition_0");opened(save);setDraft("speed > 20");
        bank.save("condition","Corner 2","speed > 30",{});QCoreApplication::processEvents();
        Check(!FindVisual(body(save),"saveScriptButton")->isEnabled(),"stale editor could overwrite another edit");
        action(body(save),"cancelSaveScriptButton");shut(save);
        action(panel,"deleteSavedCondition_0");opened(del);bank.save("condition","Corner 2","speed > 40",{});QCoreApplication::processEvents();
        Check(!FindVisual(body(del,"footer"),"confirmDeleteSavedConditionButton")->isEnabled(),"stale confirmation could delete a replacement");
        action(body(del,"footer"),"cancelDeleteSavedConditionButton");shut(del);
        const QString adjacent="#: CORNER\na\n#: Corner 2\nb\n#:\n#: Corner\nc";
        Check(bank.detachBlocks(adjacent,"corner")=="a\n#: Corner 2\nb\n#:\nc","detaching damaged adjacent/repeated or unclosed blocks");
        Check(bank.blocks(bank.withBlock({},name,adjacent)).size()==1,"nested applied markers escaped the template");
    },false,qml);
}
// Exercise the actual Qt radio behaviour, rather than only the settings setters.
// The bundled module is host-checked; there is no index, download or microphone.

// Walk the live visual tree. Looking only at themedControl (an arbitrary
// dynamic property), object names, or the QObject ownership tree misses
// unthemed controls in lazily loaded Preferences sections and popups.
void CheckThemeCoverage(const QString &qml) {
    auto &prefs=AppPreferences::Instance();
    prefs.setVoiceRunClearCommands(true);
    prefs.setVoiceFeedbackEnabled(true);
    CheckWindow(false,nullptr,[&](QQuickWindow *win,QObject *,QQuickItem *,Fixture &){
        win->resize(1420,820);win->requestActivate();QTest::qWait(100);
        auto *dialog=win->findChild<QObject*>("preferencesDialog");Check(dialog,"missing real Preferences dialog");
        dialog->setProperty("remote",QVariant::fromValue(static_cast<QObject*>(nullptr))); // no service calls
        auto *bar=dialog->property("voiceBar").value<QObject*>();
        if(bar){bar->setProperty("alwaysListening",true);}
        QSet<const QQuickItem*> found;QStringList wrong;int pages=0;QSet<QString> named;
        auto inspect=[&](QString page){
            QSet<const QQuickItem*> pageItems;
            std::function<void(QQuickItem*)> walk=[&](QQuickItem *item){
                if(!item||!item->isVisible()||item->opacity()<=0)return;
                QByteArray primitive,shared;
                static const QSet<QByteArray> primitives{"QQuickButton","QQuickToolButton","QQuickCheckBox","QQuickRadioButton","QQuickComboBox","QQuickSlider","QQuickSpinBox","QQuickTextField","QQuickTextArea","QQuickSwitch","QQuickTabButton","QQuickItemDelegate","QQuickMenuItem"};
                static const QSet<QByteArray> components{"ThemedButton","ThemedIconButton","ThemedCheckBox","ThemedRadioButton","StyledComboBox","ThemedSlider","ThemedSpinBox","ThemedTextField","ThemedTextArea","ThemedSwitch","ThemedTabButton","ThemedItemDelegate","ThemedMenuItem"};
                for(auto *m=item->metaObject();m;m=m->superClass()){
                    const QByteArray c=m->className();
                    if(primitive.isEmpty()&&primitives.contains(c))primitive=c;
                    const int cut=c.indexOf("_QML");if(cut>0&&components.contains(c.left(cut)))shared=c.left(cut);
                }
                if(!primitive.isEmpty()){
                    found.insert(item);pageItems.insert(item);if(!item->objectName().isEmpty())named.insert(item->objectName());
                    if(shared.isEmpty()){
                        const QString path=QString("%1: %2 (%3)").arg(page,QString::fromLatin1(item->metaObject()->className()),item->objectName());
                        if(!wrong.contains(path))wrong<<path;
                    }
                }
                for(auto *c:item->childItems())walk(c);
            };walk(win->contentItem());
            Check(!pageItems.isEmpty(),"no controls were inspected");
        };
        inspect("window");
        Check(QMetaObject::invokeMethod(dialog,"open"),"could not open real Preferences");
        Check(Until([&]{return dialog->property("opened").toBool();}),"Preferences stayed closed");
        for(int i=0;i<7;++i){
            dialog->setProperty("section",i);QCoreApplication::processEvents();QTest::qWait(65);
            inspect(QString("preferences-%1").arg(i));++pages;
        }
        const QString path=qEnvironmentVariable("FT_VOICE_THEME_QA_PNG");
        if(!path.isEmpty())Check(win->grabWindow().save(path),"couldn't save isolated Voice Preferences screenshot");
        std::cout<<"theme census "<<pages<<" Preferences sections, "<<found.size()<<" distinct visible controls, "<<wrong.size()<<" violations"<<std::endl;
        for(const auto &s:wrong)std::cerr<<s.toStdString()<<std::endl;
        Check(named.contains("voiceFeedbackEnabled")&&named.contains("voiceConfirmConsequences")&&named.contains("voicePauseLength"),
              "theme census missed voice confirmation/logging/pause controls");
        Check(named.contains("openVoiceFeedback")&&named.contains("copyVoiceFailures")&&named.contains("clearVoiceFeedback"),
              "theme census missed voice log buttons");
        Check(pages==7&&found.size()>=30 &&wrong.isEmpty(),"visible stock Qt control bypasses the common theme");
        // Styling isn't allowed to change how real native controls work.
        auto key=[&](QString label,Qt::Key k){auto *c=FindVisual(win->contentItem(),label);
            Check(c&&c->isVisible()&&c->isEnabled(),"missing actionable voice control");
            c->forceActiveFocus();QTest::keyClick(win,k);QCoreApplication::processEvents();};
        const bool confirm=prefs.voiceConfirmConsequences(),log=prefs.voiceFeedbackEnabled();
        key("voiceConfirmConsequences",Qt::Key_Space);Check(prefs.voiceConfirmConsequences()!=confirm,"Space failed to update confirmation");
        key("voiceFeedbackEnabled",Qt::Key_Space);Check(prefs.voiceFeedbackEnabled()!=log,"Space failed to toggle logging");
        if(bar){bar->setProperty("pauseMs",1000);key("voicePauseLength",Qt::Key_Right);
            Check(bar->property("pauseMs").toInt()==1100,"the themed pause slider lost its keyboard setting");}
        QMetaObject::invokeMethod(dialog,"close");Check(Until([&]{return !dialog->property("visible").toBool();}),"Preferences stayed open");
        // A stand-alone instance exercises the numeric field without changing
        // live remote-group settings or contacting an actual worker.
        QQmlComponent cc(qmlEngine(win),QUrl("qrc:/qt/qml/ForeverTAS/qml/ThemedSpinBox.qml"));
        std::unique_ptr<QObject> o(cc.createWithInitialProperties({{"from",0},{"to",5},{"value",2},{"editable",true}}));
        auto *spin=qobject_cast<QQuickItem*>(o.get());Check(spin,qPrintable(cc.errorString()));
        spin->setParentItem(win->contentItem());spin->setZ(3000);spin->setX(50);spin->setY(60);
        spin->forceActiveFocus();QTest::keyClick(win,Qt::Key_Up);Check(spin->property("value").toInt()==3,"keyboard numeric increment failed");
        QTest::keyClick(win,Qt::Key_Down);Check(spin->property("value").toInt()==2,"keyboard numeric decrement failed");
        auto *num=qobject_cast<QQuickItem*>(spin->property("contentItem").value<QObject*>());Check(num,"native numeric editor missing");
        num->forceActiveFocus();QTest::keyClick(win,Qt::Key_A,Qt::ControlModifier);QTest::keyClick(win,Qt::Key_4);QTest::keyClick(win,Qt::Key_Return);
        Check(spin->property("value").toInt()==4,"typed numeric value did not commit");
    },false,qml);
}

void CheckVoicePreferenceRadios(const QString &qml,const QString &modulePath,const QString &version,const QString &pinnedDigest) {
    QTemporaryDir store;Check(store.isValid(),"private module store unavailable");
    QFile module(modulePath);Check(module.open(QIODevice::ReadOnly),"bundled voice fixture unavailable");
    const auto sha=QString::fromLatin1(QCryptographicHash::hash(module.readAll(),QCryptographicHash::Sha256).toHex());
    Check(!version.isEmpty()&&sha==pinnedDigest,"voice fixture differs from build's pinned module");
    VoiceModules::Options o;o.directory=store.path();o.appVersion=QStringLiteral("0.5.0");
    o.bundled={version,modulePath,pinnedDigest,{}};
    o.publicKey=VoiceIndexPublicKey();
    int offlineRequests=0;
    o.get=[&](const QUrl &,auto done){++offlineRequests;done({},"simulated offline");};
    o.check=[](const QByteArray &wasm){return CheckVoiceModuleFile(wasm);};
    VoiceModules mods(o);
    Check(Until([&]{return !mods.checking()&&mods.activeVersion()==version;},20000),"bundled voice fixture did not pass host checks");
    auto &policy=AppPreferences::Instance();policy.setVoiceRunClearCommands(false);
    CheckWindow(false,nullptr,[&](QQuickWindow *w,QObject *,QQuickItem *,Fixture &){
        auto *p=w->findChild<QObject *>("preferencesDialog");Check(p,"Preferences missing");
        auto open=[&](VoiceModules *m){
            p->setProperty("voiceModules",QVariant::fromValue(static_cast<QObject*>(m)));
            p->setProperty("section",6);Check(QMetaObject::invokeMethod(p,"open"),"Preferences did not open");
            Check(Until([&]{return p->property("opened").toBool();}),"Preferences stayed closed");
        };
        auto close=[&]{Check(QMetaObject::invokeMethod(p,"close"),"Preferences did not close");
            Check(Until([&]{return !p->property("visible").toBool();}),"Preferences stayed open");};
        auto button=[&](const QString &name){
            auto *b=FindVisual(w->contentItem(),name);Check(b&&b->isVisible()&&b->isEnabled(),"visible radio missing");
            return b;
        };
        const QString run="voiceRunClearCommands",review="voiceReviewEveryTranscript",latest="voiceLatest",pin="voiceVersion_"+version;
        auto click=[&](const QString &name){auto *b=button(name);b->forceActiveFocus();
            QTest::keyClick(w,Qt::Key_Space);QCoreApplication::processEvents();};
        auto state=[&](VoiceModules &m,bool r,bool pinned){
            const auto checked=[&](const QString &n){return button(n)->property("checked").toBool();};
            const bool ok=checked(run)==r && checked(review)==!r && checked(pin)==pinned && checked(latest)==!pinned;
            if(!ok)std::cerr<<"radio state [run,review,latest,pin]="<<checked(run)<<checked(review)<<checked(latest)<<checked(pin)
                <<", expected "<<r<<!r<<!pinned<<pinned<<'\n';
            Check(ok,"independent radio selections were lost");
            Check(policy.voiceRunClearCommands()==r && m.choice()==(pinned?version:QString()),"radio did not update only its own setting");
        };
        open(&mods);state(mods,false,false);
        click(run);state(mods,true,false);click(pin);state(mods,true,true);
        click(review);state(mods,false,true);click(latest);state(mods,false,false);
        click(pin);click(run);state(mods,true,true);close();
        AppSettings::Instance().sync();QSettings disk;
        Check(disk.value("voice/runClearCommands").toBool(),"voice policy not saved on disk");
        VoiceModules reopened(o);Check(Until([&]{return !reopened.checking();},20000),"reopened module still checking");
        Check(reopened.choice()==version,"pinned version not saved on disk");open(&reopened);state(reopened,true,true);
        click(latest);state(reopened,true,false);close();open(&reopened);state(reopened,true,false);
        auto *checkNow=button("voiceCheckNow");Check(QMetaObject::invokeMethod(checkNow,"click"),"could not check for updates");
        QTest::qWait(100); // allow a layout pass after status appears and version delegates refresh
        auto *status=button("voiceStatus"),*ver=button(pin);
        const double gap=status->mapToScene({0,0}).y()-ver->mapToScene({0,ver->height()}).y();
        std::cout<<"one-version gap: "<<gap<<" px; button: "<<checkNow->property("text").toString().toStdString()<<'\n';
        Check(gap>=-1 && gap<=40,"large empty gap before voice status with one installed version");
        Check(Until([&]{return checkNow->property("text").toString()=="Retry";},1000),"offline check did not offer Retry");
        Check(status->property("text").toString().contains(version)&&status->property("text").toString().contains("internet connection"),
              "connection status failed to explain the installed version");
        Check(QMetaObject::invokeMethod(checkNow,"click")&&offlineRequests==2&&reopened.activeVersion()==version,"Retry did not really recheck or lost the active module");close();
        p->setProperty("voiceModules",QVariant::fromValue(static_cast<QObject *>(nullptr)));
    },false,qml);
}

}  // namespace

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    // (the engine goes before the application, however main returns)
    const auto closeEngine = qScopeGuard([] { windowEngine.reset(); });
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("LocalControlTests"));
    QStandardPaths::setTestModeEnabled(true);
    qputenv("FOREVERTAS_MCP_SOCKET", "ftas-palette-test-" + QByteArray::number(QCoreApplication::applicationPid()));
    QTemporaryDir isolatedSettings;
    if (!isolatedSettings.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, isolatedSettings.path());
    AppSettings::Instance().clear();
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // These tests check the app against the in-app reference understanding (the module's code).
    forevertas::app::UseReferenceVoiceUnderstanding();
    if(app.arguments().contains("--sweep-tab-history")){TestHistoryTabRoundtrip();return 0;}
#ifdef FOREVERTAS_LOCAL_VOICE
    if(app.arguments().contains("--sweep-diagnostic")){CheckSingleVoiceFailure(app.arguments().value(app.arguments().indexOf("--sweep-diagnostic")+1));return 0;}
#endif
    // FOREVERTAS_VOICE_GOLDEN=FILE: every voice request these tests make, with its final bindings
    // and the answer, as golden rows for voice modules (JSONL; the module must give the same answer).
    QFile golden(qEnvironmentVariable("FOREVERTAS_VOICE_GOLDEN"));
    if (!golden.fileName().isEmpty() && golden.open(QIODevice::WriteOnly | QIODevice::Truncate))
        forevertas::app::SetVoiceRequestObserver([&golden](const QJsonObject &request, const QJsonObject &answer) {
            golden.write(QJsonDocument(QJsonObject{{"mode", request.value(QLatin1String("mode"))}, {"request", request}, {"answer", answer}})
                             .toJson(QJsonDocument::Compact));
            golden.write("\n");
        });
    try {
        if (app.arguments().contains(QStringLiteral("--guided-review-input"))) {
            CheckGuidedReviewApprovalInput();
            std::cout << "PASS: " << checks << " guided review input checks\n";
            return 0;
        }
        if (app.arguments().size()==4 && app.arguments().at(1)==QStringLiteral("--replay-extraction-source-edits")) {
            CheckReplayExtractionKeepsEdits(app.arguments().at(2),app.arguments().at(3));
            std::cout << "PASS: " << checks << " replay extraction checks\n"; return 0;
        }
        if (app.arguments().contains(QStringLiteral("--voice-bar-room"))) {
            CheckVoiceBarRoom();
            return 0;
        }
        if (app.arguments().contains(QStringLiteral("--folded-guidance"))) {
            const auto wasm = app.arguments().value(app.arguments().indexOf("--folded-guidance") + 1);
            if (!wasm.isEmpty()) {
                QFile module(wasm);
                Check(module.open(QIODevice::ReadOnly), "could not read the pinned voice module fixture");
                const auto error = CheckVoiceModuleFile(module.readAll());
                Check(error.isEmpty(), qPrintable(error));
                SetVoiceUnderstanding({});
                InstallVoiceModuleChain({ModuleFile(wasm)}, "0.5.2");
            }
            CheckFoldedGuidance();
            CheckGuidanceWithoutTabs();
            std::cout << "PASS: " << checks << " folded-guidance checks\n";
            return 0;
        }
        if (app.arguments().contains(QStringLiteral("--dock-header-stability"))) {
            CheckDockHeaderStability(); std::cout << "PASS: " << checks << " header checks\n"; return 0;
        }
        if (app.arguments().contains(QStringLiteral("--condition-caret"))) {
            CheckConditionCaret(); std::cout << "PASS: " << checks << " condition caret checks\n"; return 0;
        }
        if (app.arguments().contains(QStringLiteral("--pose-yaw-scrub"))) {
            CheckPoseYawScrub(); std::cout << "PASS: " << checks << " yaw scrub checks\n"; return 0;
        }
        if (app.arguments().size()==4 && app.arguments().at(1)==QLatin1String("--velocity-direction-layers")) {
            CheckVelocityDirectionLayers(app.arguments().at(2), app.arguments().at(3));
            std::cout << "PASS: " << checks << " velocity direction layer checks\n"; return 0;
        }
        if (app.arguments().contains(QStringLiteral("--guide-install-paths"))) {
            CheckGuideInstallPaths(); std::cout << "PASS: " << checks << " guide install path checks\n"; return 0;
        }
        if(app.arguments().contains(QStringLiteral("--c8-presentation"))){
            CheckC8Presentation();std::cout<<"PASS: "<<checks<<" c8 presentation checks\n";return 0;
        }
        if(app.arguments().size()==3&&app.arguments()[1]=="--combo-readability"){
            CheckComboReadability(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" dropdown checks\n";return 0;
        }
        if(app.arguments().size()==3 && app.arguments()[1]=="--theme-coverage"){
            CheckThemeCoverage(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" live theme checks\n";return 0;
        }
        if(app.arguments().size()==3&&app.arguments()[1]=="--saved-condition-library"){
            CheckSavedConditions(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" saved-condition management checks\n";return 0;
        }
        if(app.arguments().size()==6&&app.arguments()[1]=="--voice-preference-radios"){
            CheckVoicePreferenceRadios(app.arguments()[2],app.arguments()[3],app.arguments()[4],app.arguments()[5]);
            std::cout<<"PASS: "<<checks<<" voice preference radio UI/persistence checks\n";return 0;
        }
#ifdef FOREVERTAS_LOCAL_VOICE
        if(app.arguments().size()==3 && app.arguments()[1]=="--voice-repeat-edges"){
            CheckVoiceRepeatEdges(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" voice repeat-edge checks\n";return 0;
        }
        if(app.arguments().size()==3 && app.arguments()[1]=="--voice-input-fields"){
            CheckVoiceInputFields(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" voice numeric and F8 checks\n";return 0;
        }
        if(app.arguments().size()==3 && app.arguments()[1]=="--voice-input-modes"){
            CheckVoiceInputModes(app.arguments()[2]);std::cout<<"PASS: "<<checks<<" voice-mode UI checks\n";return 0;
        }
        if(app.arguments().size()==5 && app.arguments().at(1)=="--voice-050-dump"){
            DumpVoice050Decodes(app.arguments().at(2),app.arguments().at(3),app.arguments().at(4));return 0;
        }
        if(app.arguments().size()==3 && app.arguments().at(1)=="--voice-050-first-use"){CheckVoice050FirstUse(app.arguments().at(2));return 0;}
        if(app.arguments().size()==5 && app.arguments().at(1)==QStringLiteral("--voice-050-choices")){
            CheckVoice050Choices(app.arguments().at(2),app.arguments().at(3),app.arguments().at(4));return 0;
        }
        if(app.arguments().size()==4 && app.arguments().at(1)==QStringLiteral("--voice-050-native")){
            CheckVoice050Native(app.arguments().at(2),app.arguments().at(3));return 0;
        }
#endif
        if (app.arguments().size()>=4 && app.arguments().at(1)=="--typed-clear-test") {
            CheckTypedClearCommands(app.arguments().at(2),app.arguments().at(3));return 0;
        }
        if (app.arguments().size()>=4 && app.arguments().at(1)=="--target-geometry-test") {
            CheckTargetGeometry(app.arguments().at(2),app.arguments().at(3),app.arguments().value(4),app.arguments().contains("--require-radial-module"));
            std::cout << "PASS: " << checks << " target-geometry checks\n";return 0;
        }
        if (app.arguments().contains(QStringLiteral("--review-context-test"))) {
            CheckReviewContext();
            std::cout << "PASS: " << checks << " review-context checks\n";
            return 0;
        }
        const bool benchmark = app.arguments().contains(QStringLiteral("--benchmark"));
        const int replay = app.arguments().indexOf(QStringLiteral("--replay-test"));
        if (app.arguments().size() == 5 && app.arguments().at(1) == QStringLiteral("--post052-voice-test")) {
            CheckPost052Voice(app.arguments().at(2), app.arguments().at(3), app.arguments().at(4));
            std::cout << "PASS: " << checks << " post-0.5.2 voice checks\n";
            return 0;
        }
        if (app.arguments().size() == 4 && app.arguments().at(1) == QStringLiteral("--voice-program-test")) {
            CheckVoiceProgram(app.arguments().at(2), app.arguments().at(3));
            std::cout << "PASS: " << checks << " checks\n";
            return 0;
        }
        const int registry = app.arguments().indexOf(QStringLiteral("--registry-test"));
        const int registryVoice = app.arguments().indexOf(QStringLiteral("--registry-voice-test"));
        const int registryVoice2 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-2"));
        const int registryVoice3 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-3"));
        const int registryVoice4 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-4"));
        const int registryVoice5 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-5"));
        const int registryVoice6 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-6"));
        const int journeyVoice = app.arguments().indexOf(QStringLiteral("--voice-journey-test"));
        const int journeyVoice2 = app.arguments().indexOf(QStringLiteral("--voice-journey-test-2"));
        const int registryVoice7 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-7"));
        const int registryVoice8 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-8"));
        const int registryVoice9 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-9"));
        const int registryVoice10 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-10"));
        const int registryVoice12 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-12"));
        const int registryVoice11 = app.arguments().indexOf(QStringLiteral("--registry-voice-test-11"));
        const int voice = app.arguments().indexOf(QStringLiteral("--voice-test"));
        const int strategyVoice = app.arguments().indexOf(QStringLiteral("--strategy-voice-test"));
        const int buildOnBestVoice = app.arguments().indexOf(QStringLiteral("--build-on-best-voice-test"));
        const int windowsVoice = app.arguments().indexOf(QStringLiteral("--pass-windows-voice-test"));
        const int scopedReplay = app.arguments().indexOf(QStringLiteral("--scoped-window-replay-test"));
        const int sequenceReplay = app.arguments().indexOf(QStringLiteral("--window-sequence-replay-test"));
        const int sequenceAudio = app.arguments().indexOf(QStringLiteral("--window-sequence-voice-test"));
        const int firstRunAudio = app.arguments().indexOf(QStringLiteral("--open-guide-voice-test"));
        const int compareVoice=app.arguments().indexOf(QStringLiteral("--checkpoint-comparison-voice-test"));
        const int playbackSequence=app.arguments().indexOf(QStringLiteral("--replay-playback-sequence-voice-test"));
        const int openSeekAudio=app.arguments().indexOf(QStringLiteral("--history-seek-voice-test"));
        const int historyCopyAudio = app.arguments().indexOf(QStringLiteral("--history-copy-voice-test"));
        const int bestVoice = app.arguments().indexOf(QStringLiteral("--current-best-voice-test"));
        const int subsetAudio=app.arguments().indexOf(QStringLiteral("--pass-subset-audio"));
        if (registryVoice12 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice12 + 4) return 2;
            CheckRegistryVoice12(app.arguments().at(registryVoice12 + 1), app.arguments().at(registryVoice12 + 2),
                                 app.arguments().at(registryVoice12 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice11 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice11 + 4) return 2;
            CheckRegistryVoice11(app.arguments().at(registryVoice11 + 1), app.arguments().at(registryVoice11 + 2),
                                 app.arguments().at(registryVoice11 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice10 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice10 + 4) return 2;
            CheckRegistryVoice10(app.arguments().at(registryVoice10 + 1), app.arguments().at(registryVoice10 + 2),
                                 app.arguments().at(registryVoice10 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice9 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice9 + 4) return 2;
            CheckRegistryVoice9(app.arguments().at(registryVoice9 + 1), app.arguments().at(registryVoice9 + 2),
                                app.arguments().at(registryVoice9 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice8 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice8 + 4) return 2;
            CheckRegistryVoice8(app.arguments().at(registryVoice8 + 1), app.arguments().at(registryVoice8 + 2),
                                app.arguments().at(registryVoice8 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice7 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice7 + 4) return 2;
            CheckRegistryVoice7(app.arguments().at(registryVoice7 + 1), app.arguments().at(registryVoice7 + 2),
                                app.arguments().at(registryVoice7 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (journeyVoice2 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < journeyVoice2 + 4) return 2;
            CheckVoiceJourney2(app.arguments().at(journeyVoice2 + 1), app.arguments().at(journeyVoice2 + 2),
                               app.arguments().at(journeyVoice2 + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (journeyVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < journeyVoice + 4) return 2;
            CheckVoiceJourney(app.arguments().at(journeyVoice + 1), app.arguments().at(journeyVoice + 2),
                              app.arguments().at(journeyVoice + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice2 > 0 || registryVoice3 > 0 || registryVoice4 > 0 || registryVoice5 > 0 || registryVoice6 > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            const int at = std::max({registryVoice2, registryVoice3, registryVoice4, registryVoice5, registryVoice6});
            if (app.arguments().size() < at + 4) return 2;
            (registryVoice2 > 0 ? CheckRegistryVoice2 : registryVoice3 > 0 ? CheckRegistryVoice3
             : registryVoice4 > 0 ? CheckRegistryVoice4 : registryVoice5 > 0 ? CheckRegistryVoice5 : CheckRegistryVoice6)(
                    app.arguments().at(at + 1), app.arguments().at(at + 2), app.arguments().at(at + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registryVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < registryVoice + 4) return 2;
            CheckRegistryVoice(app.arguments().at(registryVoice + 1), app.arguments().at(registryVoice + 2),
                               app.arguments().at(registryVoice + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (registry > 0) {
            if (app.arguments().size() < registry + 3) return 2;
            CheckRegistryCommands(app.arguments().at(registry + 1), app.arguments().at(registry + 2));
        } else if (playbackSequence>0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size()<playbackSequence+4) return 2;
            TestReplayPlaybackSequenceLanguage();
            CheckReplayPlaybackSequenceVoice(app.arguments().at(playbackSequence+1),app.arguments().at(playbackSequence+2),
                                             app.arguments().at(playbackSequence+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (compareVoice>0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size()<compareVoice+4) return 2;
            TestCheckpointComparisonLanguage();
            CheckCheckpointComparisonVoice(app.arguments().at(compareVoice+1),app.arguments().at(compareVoice+2),
                                           app.arguments().at(compareVoice+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (openSeekAudio>0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size()<openSeekAudio+4) return 2;
            TestOpenedReplaySequenceLanguage();
            CheckOpenedReplaySequence(app.arguments().at(openSeekAudio+1),app.arguments().at(openSeekAudio+2),
                                      app.arguments().at(openSeekAudio+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (firstRunAudio > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size()<firstRunAudio+5) return 2;
            TestFirstRunLanguage();
            CheckFirstRunNativeVoice(app.arguments().at(firstRunAudio+1),app.arguments().at(firstRunAudio+2),
                                    app.arguments().at(firstRunAudio+3),app.arguments().at(firstRunAudio+4));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (historyCopyAudio > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < historyCopyAudio + 4) return 2;
            TestHistoryCopyLanguage();
            CheckA12HistoryCopy(app.arguments().at(historyCopyAudio+1),app.arguments().at(historyCopyAudio+2),
                                app.arguments().at(historyCopyAudio+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (sequenceAudio > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < sequenceAudio + 4) return 2;
            TestWindowSequenceLanguage();
            CheckA12WindowSequence(app.arguments().at(sequenceAudio+1),app.arguments().at(sequenceAudio+2),
                                   app.arguments().at(sequenceAudio+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (sequenceReplay > 0) {
            if (app.arguments().size() < sequenceReplay + 3) return 2;
            TestWindowSequenceLanguage();
            CheckWindowSequenceNative(app.arguments().at(sequenceReplay+1),app.arguments().at(sequenceReplay+2));
        } else if (scopedReplay > 0) {
            if (app.arguments().size() < scopedReplay + 3) return 2;
            TestScopedPassWindowLanguage();
            CheckScopedWindowNative(app.arguments().at(scopedReplay+1),app.arguments().at(scopedReplay+2));
        } else if (windowsVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < windowsVoice + 4) return 2;
            TestPassWindowLanguage();
            CheckA12PassWindows(app.arguments().at(windowsVoice+1), app.arguments().at(windowsVoice+2),
                                app.arguments().at(windowsVoice+3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (subsetAudio>0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size()<subsetAudio+3) return 2;
            TestPassSubsetAudio(app.arguments().at(subsetAudio+1),app.arguments().at(subsetAudio+2));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (app.arguments().contains(QStringLiteral("--pass-subset-action"))) {
            TestPassSubsetAction();
            CheckPassSubsetVisible();
        } else if (app.arguments().contains(QStringLiteral("--direct-guidance"))) {
            CheckGuidanceDirect();
        } else if (bestVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < bestVoice + 4) return 2;
            TestCurrentBest();
            CheckCurrentBestNativeSpeech(app.arguments().at(bestVoice + 1), app.arguments().at(bestVoice + 2),
                                         app.arguments().at(bestVoice + 3));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (buildOnBestVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < buildOnBestVoice + 3) return 2;
            TestBuildOnBest();
            CheckBuildOnBestVoice(app.arguments().at(buildOnBestVoice+1),app.arguments().at(buildOnBestVoice+2));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (strategyVoice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < strategyVoice + 3) return 2;
            TestStrategySettings();
            CheckStrategySpeech(app.arguments().at(strategyVoice + 1), app.arguments().at(strategyVoice + 2));
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (voice > 0) {
#ifdef FOREVERTAS_LOCAL_VOICE
            if (app.arguments().size() < voice + 3) return 2;
            CheckSpeech(app.arguments().at(voice + 1), app.arguments().at(voice + 2), benchmark);
#else
            throw std::runtime_error("voice support is not compiled");
#endif
        } else if (replay > 0) {
            if (app.arguments().size() < replay + 3) return 2;
            CheckReplay(app.arguments().at(replay + 1), app.arguments().at(replay + 2), benchmark);
        } else {
            TestLanguage();
            TestBuildOnBest();
            TestPassWindowLanguage();
            CheckDecimalCommas();
            TestScopedPassWindowLanguage();
            TestWindowSequenceLanguage();
            TestHistoryCopyLanguage();
            TestOpenedReplaySequenceLanguage();
            TestReplayPlaybackSequenceLanguage();
            TestCheckpointComparisonLanguage();
            TestFirstRunLanguage();
            TestCurrentBest();
            TestStrategySettings();
            TestSpokenFinal();
            TestVoiceOff();
            TestProgramCommands();
            TestControllers();
            TestPassCommands();
            TestGuidedPasses();
            CheckGuidedReviewApprovalInput();
            TestPassSubsetAction();
            CheckWindow(benchmark);
            CheckReviewContext();
            if (benchmark) Benchmark();
        }
        std::cout << "PASS: " << checks << " checks\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
