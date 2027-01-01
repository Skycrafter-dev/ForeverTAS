#include "app/guided_run.h"

#include "app/app_settings.h"
#include "app/app_preferences.h"
#include "searches/algorithm_registry.h"
#include "share/share_code.h"
#include "app/search_controller.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "app/tas.h"
#include "diagnostics/diagnostics_log.h"
#include "viewer/race_viewer_controller.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickWindow>

#include <algorithm>
#include <functional>

namespace forevertas::app {
namespace {

constexpr auto kOfferedKey = "guide/offered";

// What a step waits for; once it happens the guide goes on by itself.
enum class Wait {
    None,      // Next goes on
    Watched,   // the run played through to its end
    Running,   // a search started
    Attempts,  // that many attempts
    Stopped,   // the search stopped
    Kept,      // the base changed (Keep, or an undo)
    StartTrick,// the Start trick applied to the tab
    AtStart    // the race view sent back to the start
};

// The run the race view shows on a step.
enum class Show {
    Any,   // as it is
    Base,  // the base run (Inputs), and what it does
    Best   // the search's best
};

struct Step {
    const char *panel;       // brought forward ("" none)
    const char *highlight;   // ringed ("" none)
    const char *title;
    const char *text;
    Wait wait;
    const char *waitText;
    double attempts = 0.0;   // Wait::Attempts: how many
    Show show = Show::Any;
};

// played this far: the run was watched to its end
constexpr double kWatchedMs = 18500.0;
// the race view's time at its start
constexpr double kAtStartMs = 10.0;

const Step kSteps[] = {
        {"", "", QT_TRANSLATE_NOOP("Guide", "A first look"),
         QT_TRANSLATE_NOOP("Guide", "This is **A12-Speed**, from your game, with the game's own demo run of it: it "
                                    "finishes in 19.10 s.\n\nThis guide is a demo of two searches on that run, each on "
                                    "its own: one on the finish, then one on the start. It shows how a search works. "
                                    "**It is not how a TAS project goes**: a real TAS isn't made by running these two "
                                    "one after the other."),
         Wait::None, ""},
        {"playback", "playPauseButton", QT_TRANSLATE_NOOP("Guide", "Watch the run"),
         QT_TRANSLATE_NOOP("Guide", "Press **Play** (or Space) and watch the whole run in the race view: the start, the "
                                    "long right-hand turns, the finish. The guide goes on at the finish."),
         Wait::Watched, QT_TRANSLATE_NOOP("Guide", "Press Play"), 0.0, Show::Base},
        {"inputs", "inputsPanel", QT_TRANSLATE_NOOP("Guide", "Its inputs"),
         QT_TRANSLATE_NOOP("Guide", "The **Inputs** panel shows the run tick by tick, time running down. In the middle, the "
                                    "green column is acceleration (the brake would show in red beside it). Steering grows "
                                    "out of the middle as blue bars: left for left, right for right, longer for more. The "
                                    "yellow line is the time shown in the race view.\n\nThe searches will change these "
                                    "inputs."),
         Wait::None, ""},
        {"base", "baseInputScriptSection", QT_TRANSLATE_NOOP("Guide", "The base inputs"),
         QT_TRANSLATE_NOOP("Guide", "The same inputs as text: the **base**. Every search starts from it, and nothing changes "
                                    "it until you keep a result."),
         Wait::None, ""},
        {"target", "evaluationTargetSelector", QT_TRANSLATE_NOOP("Guide", "Search 1: the finish"),
         QT_TRANSLATE_NOOP("Guide", "The target says what is better. For this search it is set to **Finish**: an attempt is "
                                    "better when it finishes sooner, measured to the nanosecond, so even the smallest gain "
                                    "counts.\n\nPoint at anything here: the Help panel explains it."),
         Wait::None, ""},
        {"passes", "passesPanel", QT_TRANSLATE_NOOP("Guide", "What may change"),
         QT_TRANSLATE_NOOP("Guide", "Three passes change the steering of the **last 4 seconds** only (their window, 15 to "
                                    "19 s): **Added inputs** adds steering, **Input changes** moves and "
                                    "changes what's there, **Removed inputs** removes some. Everything before 15 s stays as "
                                    "it is.\n\nEvery attempt draws new random changes from them."),
         Wait::None, ""},
        {"searchControls", "startSearchButton", QT_TRANSLATE_NOOP("Guide", "Search"),
         QT_TRANSLATE_NOOP("Guide", "Press **Start**. Each attempt is simulated exactly, to the finish, and the best is kept."),
         Wait::Running, QT_TRANSLATE_NOOP("Guide", "Press Start")},
        {"results", "iterationsMetricCard", QT_TRANSLATE_NOOP("Guide", "It searches"),
         QT_TRANSLATE_NOOP("Guide", "Attempts go by. **Current best** shows the best finish so far and how much faster it is "
                                    "than the base. Give it a few seconds."),
         Wait::Attempts, QT_TRANSLATE_NOOP("Guide", "Searching…"), 1500.0},
        {"results", "stopSearchButton", QT_TRANSLATE_NOOP("Guide", "Stop"),
         QT_TRANSLATE_NOOP("Guide", "Press **Stop**: the search ends."),
         Wait::Stopped, QT_TRANSLATE_NOOP("Guide", "Press Stop")},
        {"race", "runSelector", QT_TRANSLATE_NOOP("Guide", "Best and Inputs"),
         QT_TRANSLATE_NOOP("Guide", "Above the race view, **Run shown** picks the run you watch:\n\n- **Best** is the "
                                    "search's best attempt. It is shown now.\n- **Inputs** is the base, still as it "
                                    "was: the search changed nothing in it.\n\nPick one, then the other, and play them: "
                                    "the timeline, the Inputs panel and playback follow the run shown. Every run stays on "
                                    "the map as its own car."),
         Wait::None, "", 0.0, Show::Best},
        {"results", "keepInputsButton", QT_TRANSLATE_NOOP("Guide", "Keep it"),
         QT_TRANSLATE_NOOP("Guide", "Press **Keep**: Best becomes the base."),
         Wait::Kept, QT_TRANSLATE_NOOP("Guide", "Press Keep")},
        {"race", "runSelector", QT_TRANSLATE_NOOP("Guide", "Kept"),
         QT_TRANSLATE_NOOP("Guide", "The base is now the best the search found, and the race view shows **Inputs** again "
                                    "(below: how it finishes now). The old base stays in the TAS's history."),
         Wait::None, "", 0.0, Show::Base},
        {"search", "builtInSetupsButton", QT_TRANSLATE_NOOP("Guide", "Search 2: the start"),
         QT_TRANSLATE_NOOP("Guide", "A second search, on its own: the start. Here, press **Built-in setups**, pick "
                                    "**Start trick**, then **Apply to this tab**.\n\nIts target is the speed at 2.10 s, and "
                                    "its passes change the steering of the first 2 seconds: little wiggles there give "
                                    "more speed."),
         Wait::StartTrick, QT_TRANSLATE_NOOP("Guide", "Apply the Start trick")},
        {"searchControls", "startSearchButton", QT_TRANSLATE_NOOP("Guide", "Search"),
         QT_TRANSLATE_NOOP("Guide", "The target and passes now say: the most speed at 2.10 s, from the steering of the first "
                                    "2 seconds. Press **Start**."),
         Wait::Running, QT_TRANSLATE_NOOP("Guide", "Press Start")},
        {"results", "iterationsMetricCard", QT_TRANSLATE_NOOP("Guide", "It searches"),
         QT_TRANSLATE_NOOP("Guide", "These attempts only go to 2.10 s, so they're quick."),
         Wait::Attempts, QT_TRANSLATE_NOOP("Guide", "Searching…"), 3000.0},
        {"results", "stopSearchButton", QT_TRANSLATE_NOOP("Guide", "Stop"),
         QT_TRANSLATE_NOOP("Guide", "Press **Stop**."),
         Wait::Stopped, QT_TRANSLATE_NOOP("Guide", "Press Stop")},
        {"playback", "jumpStartButton", QT_TRANSLATE_NOOP("Guide", "Back to the start"),
         QT_TRANSLATE_NOOP("Guide", "The race view shows **Best**, the new start. To watch it from the beginning, press the "
                                    "**arrow back to the start**."),
         Wait::AtStart, QT_TRANSLATE_NOOP("Guide", "Press the arrow"), 0.0, Show::Best},
        {"results", "keepInputsButton", QT_TRANSLATE_NOOP("Guide", "Watch it, keep it"),
         QT_TRANSLATE_NOOP("Guide", "Press **Play** to watch the first seconds of Best (Run shown > Inputs to compare with the "
                                    "old start). Then press **Keep**: the faster start becomes the base."),
         Wait::Kept, QT_TRANSLATE_NOOP("Guide", "Press Keep")},
        {"playback", "jumpStartButton", QT_TRANSLATE_NOOP("Guide", "Watch it to the end"),
         QT_TRANSLATE_NOOP("Guide", "Now the whole run: press the **arrow back to the start**, then **Play**, and watch to the "
                                    "finish."),
         Wait::Watched, QT_TRANSLATE_NOOP("Guide", "Press the arrow, then Play"), 0.0, Show::Base},
        {"", "", QT_TRANSLATE_NOOP("Guide", "Everything after it moved"),
         QT_TRANSLATE_NOOP("Guide", "The start is faster, so every input after it now happens a little elsewhere on the "
                                    "track: the line can go wrong, and the finish the first search won with it (below: "
                                    "what this run does now). A change early in a run changes all of what follows."),
         Wait::None, "", 0.0, Show::Base},
        {"", "", QT_TRANSLATE_NOOP("Guide", "Undo"),
         QT_TRANSLATE_NOOP("Guide", "Press **Ctrl+Z** (Edit > Undo): the base goes back to the run before the start search. "
                                    "Nothing you keep is ever lost: every base the TAS had is in its history (the TASes "
                                    "panel)."),
         Wait::Kept, QT_TRANSLATE_NOOP("Guide", "Press Ctrl+Z"), 0.0, Show::Base},
        {"", "", QT_TRANSLATE_NOOP("Guide", "Done"),
         QT_TRANSLATE_NOOP("Guide", "Two searches, each the same way: a target says what is better, passes say what may "
                                    "change, the search tries, you keep the best.\n\nThe **Help** panel explains anything "
                                    "you point at; **Ctrl+M** opens the manual there. The **manual** (Help > Manual) "
                                    "explains each part, with diagrams."),
         Wait::None, "", 0.0, Show::Base},
};

// The finish of A12-Speed: the steering of its last 4 s, the finish time.
share::ShareSettings FinishSetup() {
    share::ShareSettings settings;
    settings.search = OptionConfiguration{kBasicBruteForceSearchId, {{"autoPromoteBest", "true"}, {"collectAttempts", "0"}}};
    const auto pass = [](const char *id, std::initializer_list<std::pair<const std::string, std::string>> more) {
        OptionSettings values(more);
        values["minTimeMs"] = "15000";
        values["maxTimeMs"] = "19000";
        return share::SharePass{{id, std::move(values)}, true, std::nullopt};
    };
    settings.passes = std::vector<share::SharePass>{
            pass(kInputInsertionModifierId, {{"steerEnabled", "true"}, {"steerMaxHoldMs", "0"},
                                             {"accelerateEnabled", "false"}, {"brakeEnabled", "false"}}),
            pass(kExistingEventPerturbationModifierId, {{"toggleAccelerate", "false"}, {"toggleBrake", "false"}}),
            pass(kInputDeletionModifierId, {{"steerEnabled", "true"}, {"accelerateEnabled", "false"}, {"brakeEnabled", "false"}})};
    settings.target = OptionConfiguration{kPreciseFinishTimeEvaluationId, {}};
    settings.conditionScript = "";
    settings.simulationHorizonMs = 20000u;
    return settings;
}

}  // namespace

GuidedRun &GuidedRun::Instance() {
    static GuidedRun *guide = new GuidedRun();
    return *guide;
}

GuidedRun::GuidedRun() {
    follow_.setInterval(150);
    connect(&follow_, &QTimer::timeout, this, &GuidedRun::follow);
}

int GuidedRun::stepCount() const { return static_cast<int>(std::size(kSteps)); }

QString GuidedRun::title() const { return tr(kSteps[step_].title); }

QString GuidedRun::text() const { return tr(kSteps[step_].text); }

QString GuidedRun::waitingFor() const {
    if (waitDone()) return {};
    if (kSteps[step_].wait == Wait::Watched && played_) return tr("Watching to the finish…");
    return tr(kSteps[step_].waitText);
}

bool GuidedRun::last() const { return step_ + 1 == stepCount(); }

bool GuidedRun::offered() const {
    // nobody to offer it to without a screen (offscreen runs, the tests)
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) return true;
    return AppSettings::Instance().value(QLatin1String(kOfferedKey), false).toBool();
}

void GuidedRun::markOffered() {
    if (offered()) return;
    AppSettings::Instance().setValue(QLatin1String(kOfferedKey), true);
    emit offeredChanged();
}

void GuidedRun::attach(QObject *window, QObject *tabs, QObject *layout) {
    const auto *const owner=qobject_cast<TabManager *>(tabs);
    if (tabs_!=owner && (active_ || opening_)) close();
    window_ = qobject_cast<QQuickWindow *>(window);
    tabs_ = qobject_cast<TabManager *>(tabs);
    layout_ = layout;
}

TabSession *GuidedRun::sampleTab() const {
    if (tabs_ == nullptr || sampleTabId_.isEmpty()) return nullptr;
    const int index = tabs_->indexOf(sampleTabId_);
    return index < 0 ? nullptr : tabs_->tabAt(index);
}

bool GuidedRun::showingSample(const TabSession *tab) const {
    return active_ && tab && sampleTab()==tab;
}

void GuidedRun::start() {
    markOffered();
    // The window's tabs may be set after the singleton loads.
    if (!tabs_ && window_) tabs_=qobject_cast<TabManager *>(window_->property("tabs").value<QObject *>());
    if (!tabs_ || opening_) return;
    active_=true;
    step_=0;
    problem_.clear();
    const auto started=openSample(false,{},[this](TabSession *tab,const QString &error) {
        if (tab) return;
        problem_=error;
        emit changed();
    });
    if (!started.ticket) {
        problem_=started.problem;
        emit changed();
    }
}

GuidedRun::LocalOpen GuidedRun::startLocal(TabManager &tabs, SourceStillValid valid, Opened done) {
    if (tabs_!=&tabs || !valid || !done) return {0,tr("Guided first run is unavailable in this window.")};
    if (opening_ || active_) return {0,tr("Guided first run is already open or loading.")};
    return openSample(true,std::move(valid),std::move(done));
}

void GuidedRun::cancelLocal(quint64 ticket) {
    if (!ticket || !opening_ || openSerial_!=ticket) return;
    ++openSerial_;
    opening_=false;
    emit changed();
}

QString InstalledA12GuideReplay(const QString &packsDirectory) {
    if (packsDirectory.isEmpty()) return {};
    const QFileInfo packs(QDir::cleanPath(packsDirectory));
    if (!packs.isDir()) return {};
    // Resolve only the installed game's known guide path. Some installs
    // use different on-disk capitalization: use the actual entry, and
    // prefer the exact spelling if there is a case-folding collision.
    const auto child=[](const QString &directory, const QString &name, QDir::Filter type) {
        if (directory.isEmpty()) return QString{};
        QString folded;
        bool ambiguous=false;
        for (const QFileInfo &entry : QDir(directory).entryInfoList(type | QDir::NoDotAndDotDot)) {
            if (!entry.isReadable()) continue;
            const auto leaf=entry.fileName();
            if (leaf==name) return entry.absoluteFilePath();
            if (leaf.compare(name,Qt::CaseInsensitive)==0) {
                if (!folded.isEmpty()) ambiguous=true;
                folded=entry.absoluteFilePath();
            }
        }
        return ambiguous ? QString{} : folded;
    };
    const auto parent=packs.absolutePath();
    auto directory=QFileInfo(parent).fileName().compare(QLatin1String("GameData"),Qt::CaseInsensitive)==0
            ? parent : child(parent,QStringLiteral("GameData"),QDir::Dirs);
    for (const auto *name : {"Tracks","Campaigns","Nations"}) {
        directory=child(directory,QString::fromLatin1(name),QDir::Dirs);
        if (directory.isEmpty()) return {};
    }
    const auto sample=QStringLiteral("A12-Speed.Replay.gbx");
    if (const auto standard=child(child(directory,QStringLiteral("White"),QDir::Dirs),sample,QDir::Files);
        !standard.isEmpty()) return standard;
    // Some editions put the demo under a translated tier. Keep the
    // fallback inside Nations, looking only one tier deep for that
    // exact replay name. Never pick between distinct fallback matches.
    QString found;
    for (const QFileInfo &tier : QDir(directory).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto candidate=child(tier.absoluteFilePath(),sample,QDir::Files);
        if (candidate.isEmpty()) continue;
        if (!found.isEmpty() && QFileInfo(found).canonicalFilePath()!=QFileInfo(candidate).canonicalFilePath())
            return {};
        found=candidate;
    }
    return found;
}

GuidedRun::LocalOpen GuidedRun::openSample(bool isolated, SourceStillValid valid, Opened done) {
    const QString packs=AppPreferences::Instance().packsDirectory();
    if (packs.isEmpty()) return {0,tr("Set the game's Packs folder first (File > Set packs folder).")};
    // A12-Speed and its demo run are shipped by the installed game: the
    // user cannot select an arbitrary file via this entry point.
    const auto replay=InstalledA12GuideReplay(packs);
    if (replay.isEmpty())
        return {0,tr("A12-Speed’s demo replay wasn't found for the selected Packs folder. "
                     "Choose the Packs folder from your TrackMania installation (File > Set packs folder).")};
    const QPointer<TabManager> owner=tabs_;
    const auto ticket=++openSerial_;
    opening_=true;
    emit changed();
    owner->planFileOpen(replay,[this,owner,ticket,isolated,packs,replay,valid=std::move(valid),done=std::move(done)]
            (const QVariantMap &plan,const QString &error) {
        if (!owner || tabs_!=owner || !opening_ || openSerial_!=ticket) return;
        const bool current=AppPreferences::Instance().packsDirectory()==packs && (!valid || valid());
        if (!owner || tabs_!=owner || !opening_ || openSerial_!=ticket) return;
        opening_=false;
        if (!current) {
            emit changed();
            done(nullptr,tr("The source tab or game setup changed. No guide was opened."));
            return;
        }
        if (!error.isEmpty() || plan.value(QStringLiteral("path")).toString()!=replay ||
            plan.value(QStringLiteral("mapName")).toString().compare(QLatin1String("A12-Speed"),Qt::CaseInsensitive)!=0 ||
            plan.value(QStringLiteral("mapKey")).toString().isEmpty() ||
            !plan.value(QStringLiteral("hasInputs")).toBool() ||
            plan.value(QStringLiteral("inputs")).toString().isEmpty()) {
            emit changed();
            done(nullptr,tr("The installed A12-Speed demo and its inputs could not be loaded."));
            return;
        }
        const int index = isolated ? owner->openPreparedNewTab(plan)
                                   : owner->openPrepared(plan,QStringLiteral("new"),true);
        TabSession *const tab=owner->tabAt(index);
        if (!tab || !tab->tas() || tab->tas()->baseScript()!=plan.value(QStringLiteral("inputs")).toString()) {
            emit changed();
            done(nullptr,tr("The guide tab could not be verified."));
            return;
        }
        sampleTabId_=tab->id();
        if (!tab->controller()->applyShareSettings(FinishSetup())) {
            emit changed();
            done(nullptr,tr("The guide tab opened, but its built-in setup did not load."));
            return;
        }
        tab->controller()->setPreviewExtentMs(QStringLiteral("20000"));
        diagnostics::Log("guided run: A12-Speed opened in tab %s",qUtf8Printable(tab->name()));
        if (isolated) markOffered();
        active_=true;
        problem_.clear();
        watchTab();
        enter(0);
        done(tab,{});
    },false);
    return {ticket,{}};
}

void GuidedRun::watchTab() {
    for (const QMetaObject::Connection &connection : std::as_const(connections_)) disconnect(connection);
    connections_.clear();
    TabSession *const tab = sampleTab();
    if (tab == nullptr) return;
    const auto refresh = [this] {
        emit changed();
        goOnWhenDone();
    };
    connections_ << connect(tab->viewer(), &viewer::RaceViewerController::playbackChanged, this, [this, tab] {
        if (tab->viewer()->playing()) played_ = true;
        emit changed();
        goOnWhenDone();
    });
    connections_ << connect(tab->controller(), &SearchController::runningChanged, this, [this, tab] {
        if (tab->controller()->running()) ran_ = true;
        else if (ran_) stopped_ = true;
        emit changed();
        goOnWhenDone();
    });
    connections_ << connect(tab->controller(), &SearchController::metricsChanged, this, [this] {
        if (kSteps[step_].wait == Wait::Attempts) goOnWhenDone();
    });
    connections_ << connect(tab->controller(), &SearchController::evaluationTargetIdChanged, this, refresh);
    connections_ << connect(tab->controller(), &SearchController::simulationHorizonMsChanged, this, refresh);
    if (tab->tas() != nullptr) {
        connections_ << connect(tab->tas(), &Tas::baseChanged, this, [this] {
            kept_ = true;
            emit changed();
            goOnWhenDone();
        });
    }
    connections_ << connect(tabs_, &TabManager::currentChanged, this, refresh);
}

bool GuidedRun::waitDone() const {
    const TabSession *const tab = sampleTab();
    switch (kSteps[step_].wait) {
    case Wait::None: return true;
    case Wait::Watched:
        return played_ && tab != nullptr && tab->viewer()->presentationTimeMs() >= kWatchedMs;
    case Wait::Running: return ran_;
    case Wait::Attempts: return tab != nullptr && tab->controller()->attemptCount() >= kSteps[step_].attempts;
    case Wait::Stopped: return stopped_ || (tab != nullptr && !tab->controller()->running() && ran_);
    case Wait::Kept: return kept_;
    case Wait::StartTrick:
        return tab != nullptr && tab->controller()->evaluationTargetId() == QLatin1String(kVelocityEvaluationId) &&
               tab->controller()->simulationHorizonMs() == QLatin1String("2100");
    case Wait::AtStart:
        return leftStart_ && tab != nullptr && !tab->viewer()->playing() &&
               tab->viewer()->presentationTimeMs() <= kAtStartMs;
    }
    return true;
}

void GuidedRun::enter(int step) {
    step_ = std::clamp(step, 0, stepCount() - 1);
    // a step's wait counts from the step on
    played_ = false;
    kept_ = false;
    if (kSteps[step_].wait == Wait::Running) ran_ = false;
    if (kSteps[step_].wait == Wait::Stopped) stopped_ = false;
    // the step's panel forward, in the sample's tab
    if (TabSession *const tab = sampleTab(); tab != nullptr && tabs_->current() != tab)
        tabs_->setCurrentIndex(tabs_->indexOf(tab->id()));
    // back to the start counts once the view is somewhere else
    leftStart_ = false;
    if (const TabSession *const tab = sampleTab(); tab != nullptr)
        leftStart_ = tab->viewer()->presentationTimeMs() > kAtStartMs;
    const QString panel = QString::fromLatin1(kSteps[step_].panel);
    if (layout_ != nullptr && !panel.isEmpty()) {
        bool open = false;
        QMetaObject::invokeMethod(layout_, "isOpen", Q_RETURN_ARG(bool, open), Q_ARG(QString, panel));
        if (!open) QMetaObject::invokeMethod(layout_, "setOpen", Q_ARG(QString, panel), Q_ARG(bool, true));
        QString group;
        QMetaObject::invokeMethod(layout_, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, panel));
        if (!group.isEmpty()) QMetaObject::invokeMethod(layout_, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, panel));
    }
    // the run to watch in the race view
    if (TabSession *const tab = sampleTab(); tab != nullptr && kSteps[step_].show != Show::Any) {
        const QString run = kSteps[step_].show == Show::Base ? QStringLiteral("preview") : QStringLiteral("best");
        const QVariantList runs = tab->viewer()->runOptions();
        if (std::any_of(runs.cbegin(), runs.cend(), [&](const QVariant &each) {
                return each.toMap().value(QStringLiteral("id")).toString() == run;
            })) {
            tab->viewer()->setSelectedRunId(run);
        }
    }
    follow_.start();
    follow();
    emit changed();
}

// A step that waited goes on once it happened (later: from the signal's own
// handler, never inside it).
void GuidedRun::goOnWhenDone() {
    if (!active_ || kSteps[step_].wait == Wait::None || !waitDone()) return;
    const int step = step_;
    QTimer::singleShot(0, this, [this, step] {
        if (active_ && step_ == step && waitDone()) next();
    });
}

void GuidedRun::next() {
    if (!active_) return;
    if (last()) {
        close();
        return;
    }
    enter(step_ + 1);
}

void GuidedRun::back() {
    if (active_ && step_ > 0) enter(step_ - 1);
}

void GuidedRun::close() {
    ++openSerial_;
    opening_ = false;
    active_ = false;
    follow_.stop();
    for (const QMetaObject::Connection &connection : std::as_const(connections_)) disconnect(connection);
    connections_.clear();
    highlight_ = {};
    emit highlightChanged();
    emit changed();
}

// The visible item of that name, its smallest (a button over its row).
QQuickItem *GuidedRun::find(const QString &objectName) const {
    if (window_ == nullptr || objectName.isEmpty()) return nullptr;
    QQuickItem *best = nullptr;
    double bestArea = 0.0;
    std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (!item->isVisible()) return;
        if (item->objectName() == objectName && item->width() > 1 && item->height() > 1) {
            const double area = item->width() * item->height();
            if (best == nullptr || area < bestArea) {
                best = item;
                bestArea = area;
            }
        }
        for (QQuickItem *child : item->childItems()) visit(child);
    };
    visit(window_->contentItem());
    return best;
}

void GuidedRun::follow() {
    // the waits on where the race view is
    if (const TabSession *const tab = sampleTab(); active_ && tab != nullptr) {
        if (tab->viewer()->presentationTimeMs() > kAtStartMs) leftStart_ = true;
        const Wait wait = kSteps[step_].wait;
        if (wait == Wait::Watched || wait == Wait::AtStart) {
            if (const QString waiting = waitingFor(); waiting != followedWaiting_) {
                followedWaiting_ = waiting;
                emit changed();
            }
            goOnWhenDone();
        }
    }
    QRectF rect, area;
    if (active_) {
        if (QQuickItem *item = find(QString::fromLatin1(kSteps[step_].highlight))) {
            rect = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            // what of it shows: cut by the views that clip it (a panel scrolls)
            for (QQuickItem *parent = item->parentItem(); parent != nullptr; parent = parent->parentItem()) {
                const QRectF bounds = parent->mapRectToScene(QRectF(0, 0, parent->width(), parent->height()));
                if (parent->clip()) rect = rect.intersected(bounds);
                // its panel (a dock panel's name ends in "Panel")
                if (area.isEmpty() && parent->objectName().endsWith(QLatin1String("Panel"))) area = bounds;
            }
            if (item->objectName().endsWith(QLatin1String("Panel"))) area = rect;
            if (area.isEmpty()) area = rect;
        }
    }
    // what the base run does
    QString outcome;
    if (const TabSession *const tab = sampleTab(); active_ && tab != nullptr && kSteps[step_].show == Show::Base &&
                                                   tab->viewer()->selectedRunId() == QLatin1String("preview")) {
        const double finish = tab->viewer()->selectedRunFinishTime();
        outcome = finish < 0.0 ? tr("The base run doesn't finish.")
                               : tr("The base run finishes in %1 s.").arg(finish / 1000.0, 0, 'f', 2);
    }
    if (outcome != outcome_) {
        outcome_ = outcome;
        emit outcomeChanged();
    }
    if (rect != highlight_ || area != area_) {
        highlight_ = rect;
        area_ = area;
        emit highlightChanged();
    }
}

QPointF GuidedRun::cardPosition(const QSizeF &card, const QSizeF &window, const QRectF &area) const {
    const QRectF &highlight = area;
    constexpr double kGap = 18.0, kMargin = 16.0;
    const auto clampY = [&](double y) { return std::clamp(y, kMargin, std::max(kMargin, window.height() - card.height() - kMargin)); };
    const auto clampX = [&](double x) { return std::clamp(x, kMargin, std::max(kMargin, window.width() - card.width() - kMargin)); };
    if (highlight.isEmpty()) return {(window.width() - card.width()) / 2, (window.height() - card.height()) / 2};
    // beside it, right or left; else under or over it
    if (highlight.right() + kGap + card.width() + kMargin <= window.width())
        return {highlight.right() + kGap, clampY(highlight.center().y() - card.height() / 2)};
    if (highlight.left() - kGap - card.width() >= kMargin)
        return {highlight.left() - kGap - card.width(), clampY(highlight.center().y() - card.height() / 2)};
    if (highlight.bottom() + kGap + card.height() + kMargin <= window.height())
        return {clampX(highlight.center().x() - card.width() / 2), highlight.bottom() + kGap};
    return {clampX(highlight.center().x() - card.width() / 2), clampY(highlight.top() - kGap - card.height())};
}

}  // namespace forevertas::app
