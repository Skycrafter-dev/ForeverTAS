#include "app/together_link.h"

#include "app/app_preferences.h"
#include "app/autorestart_options.h"
#include "app/background_threads.h"
#include "app/history_model.h"
#include "app/remote/remote_search.h"
#include "app/search_controller.h"
#include "app/search_diagnostic.h"
#include "app/search_session_store.h"
#include "app/share_codes.h"
#include "app/share_variant.h"
#include "app/tab_manager.h"
#include "diagnostics/diagnostics_log.h"
#include "replay_file_io.h"
#include "share/share_code.h"
#include "share/share_run.h"

#include <QClipboard>
#include <QDateTime>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonObject>
#include <QLocale>
#include <QThread>

#include <forevervalidator/experimental/challenge_content.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace forevertas::app {
namespace {

// A session's map in a run code: the map and its seed, no inputs, the state a second in.
constexpr std::uint32_t kMapCheckMs = 1000u;
// The longest run simulated for someone's car.
constexpr std::uint64_t kCarLimitMs = 15u * 60u * 1000u;

QString RaceTime(double seconds, int decimals) {
    const double total = std::abs(seconds);
    const int minutes = static_cast<int>(total / 60.0);
    QString text = QString::number(total - minutes * 60.0, 'f', decimals);
    if (minutes > 0) {
        if (text.indexOf(QLatin1Char('.')) == 1 || text.size() == 1) text.prepend(QLatin1Char('0'));
        text = QString::number(minutes) + QLatin1Char(':') + text;
    }
    return (seconds < 0 ? QStringLiteral("-") : QString()) + text;
}

// A result value as the window shows it (the kinds of SearchSessionStore's columns), with its unit; with
// `signedValue`, a difference with its sign.
QString FormatValue(const QString &kind, double value, bool signedValue) {
    QString text, unit;
    if (kind == QLatin1String("time") || kind == QLatin1String("elapsed")) {
        text = RaceTime(value / 1000.0, 2);
    } else if (kind == QLatin1String("finishTime")) {
        text = RaceTime(value / 1e9, 2);
    } else if (kind == QLatin1String("speed")) {
        text = QString::number(value * 3.6, 'f', 2);
        unit = QStringLiteral(" km/h");
    } else if (kind == QLatin1String("distance")) {
        text = QString::number(value, 'f', 3);
        unit = QStringLiteral(" m");
    } else if (kind == QLatin1String("integer")) {
        text = QString::number(value, 'f', 0);
    } else {
        text = QString::number(value, 'f', 3);
    }
    if (signedValue && value > 0) text.prepend(QLatin1Char('+'));
    return text + unit;
}

// A History row's (or the live best's) first column: {label, kind, value}.
struct FirstColumn {
    QString label, kind;
    double value = 0.0;
    bool ok = false;
};

FirstColumn FirstColumnOf(const QVariantMap &row) {
    FirstColumn first;
    const QVariantList columns = row.value(QStringLiteral("columns")).toList();
    const QVariantList metrics = row.value(QStringLiteral("metrics")).toList();
    if (columns.isEmpty() || metrics.isEmpty()) return first;
    const QVariantMap column = columns.first().toMap();
    bool number = false;
    first.value = metrics.first().toDouble(&number);
    first.ok = number && std::isfinite(first.value) && !metrics.first().isNull();
    first.label = column.value(QStringLiteral("label")).toString();
    first.kind = column.value(QStringLiteral("kind")).toString();
    return first;
}

QString ResultOf(const QVariantMap &row) {
    const FirstColumn first = FirstColumnOf(row);
    if (!first.ok) return {};
    return (first.label.isEmpty() ? QString() : first.label + QLatin1Char(' ')) + FormatValue(first.kind, first.value, false);
}

// A tab's setup as a settings code ("" when it cannot be one).
QString SettingsCodeOf(const SearchController &controller) {
    share::ShareSettings settings = controller.shareSettings();
    settings.mapKey.clear();   // (the session's)
    settings.mapName.clear();
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(settings);
    return encoded.problem ? QString() : QString::fromStdString(encoded.text);
}

}  // namespace

// What TabManager::openPrepared opens: a run on the session's map (known here: nothing to load).
QVariantMap TogetherLink::planOf(const QString &name, const QString &label, const QString &inputs,
                                 std::optional<std::uint32_t> seed, const QVariantMap &source) const {
    const QVariantList tases = tabs_.tasChoices(mapKey_, scenario_, seed, !inputs.isEmpty());
    const TabSession *const active = tabs_.current();
    QVariantMap plan{{QStringLiteral("path"), scenario_},
                     {QStringLiteral("mapKey"), mapKey_},
                     {QStringLiteral("mapName"), mapName_},
                     {QStringLiteral("name"), name.isEmpty() ? mapName_ : name},
                     {QStringLiteral("hasInputs"), !inputs.isEmpty()},
                     {QStringLiteral("inputs"), inputs},
                     {QStringLiteral("tases"), tases},
                     {QStringLiteral("runLabel"), label},
                     {QStringLiteral("activeTabEmpty"),
                      active == nullptr || active->tas() == nullptr || !active->tas()->stored()},
                     {QStringLiteral("activeTabSearching"), active != nullptr && active->controller()->running()}};
    if (seed) plan.insert(QStringLiteral("validationSeed"), static_cast<qint64>(*seed));
    plan.insert(QStringLiteral("together"), true);
    if (!source.isEmpty()) {
        plan.insert(QStringLiteral("kind"), QStringLiteral("branch"));
        plan.insert(QStringLiteral("source"), source);
    }
    return plan;
}

TogetherLink::TogetherLink(TabManager &tabs, remote::RemoteSearch *remote, QObject *parent)
    : QObject(parent), tabs_(tabs), remote_(remote) {
    session_.setRemoteSearch(remote);
    // the others' History rows in the History panel, on the session's map
    connect(this, &TogetherLink::mapChanged, this, [this] {
        // the people lending here search only on the session's map
        if (remote_ != nullptr) remote_->setSessionMapKey(mapReady_ ? mapKey_ : QString());
        HistoryModel *const history = tabs_.history();
        if (history == nullptr) return;
        if (mapReady_)
            history->addSource(session_.history(),
                               {{QStringLiteral("owner"), QStringLiteral("personName")},
                                {QStringLiteral("ownerId"), QStringLiteral("person")},
                                {QStringLiteral("resultText"), QStringLiteral("result")},
                                {QStringLiteral("changeText"), QStringLiteral("gain")}},
                               mapKey_);
        else
            history->removeSource(session_.history());
    });
    session_.setInputsProvider([this](const QString &rowId, QString *inputs, qint64 *seed) {
        return rowInputs(rowId, inputs, seed);
    });
    connect(&session_, &remote::TogetherSession::statusChanged, this, &TogetherLink::sessionStatusChanged);
    connect(&session_, &remote::TogetherSession::sessionChanged, this, &TogetherLink::sessionStatusChanged);
    connect(&session_, &remote::TogetherSession::inputsReceived, this,
            [this](const QString &person, const QString &rowId, const QString &inputs, qint64 seed, const QString &error) {
                if (!error.isEmpty()) {
                    emit refused(tr("That row can't be branched: %1").arg(error));
                    return;
                }
                const auto *history = static_cast<remote::TogetherListModel *>(session_.history());
                QString tasName;
                for (int row = 0; row < history->count(); ++row) {
                    const QVariantMap values = history->get(row);
                    if (values.value(QStringLiteral("person")) == person && values.value(QStringLiteral("rowId")) == rowId)
                        tasName = values.value(QStringLiteral("tasName")).toString();
                }
                const QString who = session_.personName(person);
                // (a TAS of yours: named for where it comes from)
                openRun(tasName.isEmpty() ? tr("from %1").arg(who) : tr("%1 from %2").arg(tasName, who),
                        tr("%1's History row").arg(who), inputs, seed,
                        {{QStringLiteral("person"), who}, {QStringLiteral("tasName"), tasName},
                         {QStringLiteral("row"), rowId}});
            });
    const auto carsSoon = [this] {
        if (mapReady_ && !closing_ && !carsTimer_.isActive()) carsTimer_.start();
    };
    connect(&session_, &remote::TogetherSession::bestReceived, this, carsSoon);
    connect(&session_, &remote::TogetherSession::shownTasChanged, this, carsSoon);
    connect(&session_, &remote::TogetherSession::personLeft, this, [this](const QString &person) {
        if (cars_.erase(person) != 0) showCars();
        if (person == following_) setFollowing({});
    });
    // following someone who went away: their place no longer moves
    connect(session_.people(), &QAbstractItemModel::dataChanged, this, [this] {
        if (following_.isEmpty()) return;
        const QVariantMap row = static_cast<remote::TogetherListModel *>(session_.people())->row(following_);
        if (row.isEmpty() || row.value(QStringLiteral("away")).toBool()) setFollowing({});
        else emit followingChanged();   // (a new name)
    });
    publishTimer_.setInterval(500);
    connect(&publishTimer_, &QTimer::timeout, this, &TogetherLink::publish);
    carsTimer_.setSingleShot(true);
    carsTimer_.setInterval(800);
    connect(&carsTimer_, &QTimer::timeout, this, &TogetherLink::updateCars);
    connect(&AppPreferences::Instance(), &AppPreferences::togetherCarsChanged, this, [this] {
        if (AppPreferences::Instance().togetherCars()) updateCars();
        else tabs_.setExtraGhosts(mapKey_, {});
    });
    connect(&tabs_, &TabManager::countChanged, this, &TogetherLink::watchTabs);
    connect(&tabs_, &TabManager::shutdownRequested, this, &TogetherLink::requestShutdown);
    watchTabs();
}

TogetherLink::~TogetherLink() {
    if (mapCheckOver_) mapCheckOver_->store(true);
    ++generation_;
}

void TogetherLink::setBusy(const QString &busy, const QString &problem) {
    if (busy == busy_ && problem == problem_) return;
    busy_ = busy;
    problem_ = problem;
    emit busyChanged();
}

void TogetherLink::setMapQuestion(const QString &question) {
    if (question == mapQuestion_) return;
    mapQuestion_ = question;
    emit mapQuestionChanged();
}

void TogetherLink::requestShutdown() {
    closing_ = true;
    publishTimer_.stop();
    carsTimer_.stop();
    if (mapCheckOver_) mapCheckOver_->store(true);
}

void TogetherLink::reset() {
    ++generation_;
    setMapQuestion({});
    if (mapCheckOver_) mapCheckOver_->store(true);   // (a session's map still being checked)
    mapCheckOver_.reset();
    joining_ = false;
    starting_ = false;
    const bool hadMap = mapReady_ || !mapKey_.isEmpty();
    if (!cars_.empty()) tabs_.setExtraGhosts(mapKey_, {});
    cars_.clear();
    simulating_.clear();
    mapReady_ = false;
    mapKey_.clear();
    mapName_.clear();
    scenario_.clear();
    rows_.clear();
    lastMetric_.clear();
    publishTimer_.stop();
    carsTimer_.stop();
    if (sharedCount_ != 0) {
        sharedCount_ = 0;
        emit sharedChanged();
    }
    if (hadMap) emit mapChanged();
}

void TogetherLink::start(const QString &name, const QString &group) {
    if (closing_) return;
    TabSession *const tab = tabs_.current();
    Tas *const tas = tab != nullptr ? tab->tas() : nullptr;
    if (tas == nullptr || !tas->stored() || tas->scenarioPath().isEmpty()) {
        setBusy({}, tr("Open a map in this tab first: the session is on the shown tab's map."));
        return;
    }
    const QString packs = AppPreferences::Instance().packsDirectory();
    if (packs.isEmpty()) {
        setBusy({}, tr("Set the Packs folder first (File > Set packs folder)."));
        return;
    }
    session_.leave();
    reset();
    if (!lastSession_.isEmpty()) {
        lastSession_.clear();
        emit lastSessionChanged();
    }
    mapKey_ = tas->mapKey();
    mapName_ = tas->mapName();
    setBusy(tr("Putting the map in a run code..."));
    const quint64 generation = generation_;
    const QString scenario = tas->scenarioPath();
    const std::optional<std::uint32_t> seed = tas->validationSeed();
    QPointer<TogetherLink> self(this);
    QThread *const thread = NewBackgroundThread("making the session's map code",
                                                 [self, generation, packs, scenario, seed, name, group] {
        const share::MadeRunCode made = share::MakeRunCode(
                {packs.toStdString(), scenario.toUtf8().toStdString(), seed}, std::string_view(), kMapCheckMs);
        share::RebuiltMap rebuilt;
        if (made.error.empty()) rebuilt = share::RebuildRunMap(made.run, ShareMapsDirectory().toUtf8().toStdString());
        const QString error = !made.error.empty() ? QString::fromStdString(made.error)
                                                  : QString::fromStdString(rebuilt.error);
        const QString code = QString::fromStdString(made.text);
        const QString path = QString::fromStdString(rebuilt.path);
        const std::uint32_t mapSeed = made.run.validationSeed;
        QMetaObject::invokeMethod(qApp, [self, generation, error, code, path, mapSeed, name, group] {
            if (self == nullptr || self->closing_ || generation != self->generation_) return;
            if (!error.isEmpty()) {
                self->setBusy({}, tr("No session: %1").arg(error));
                return;
            }
            self->scenario_ = path;
            self->mapSeed_ = mapSeed;
            self->setBusy(tr("Starting the session..."));
            self->starting_ = true;
            self->session_.create(self->mapKey_, self->mapName_, code, name, group);
        }, Qt::QueuedConnection);
    });
    thread->start();
}

void TogetherLink::join(const QString &invite) {
    if (remote::TogetherSession::SessionOfInvite(invite).isEmpty()) {
        setBusy({}, tr("This is not an invite to a session: it looks like ABCD2345-EFGH6789JKMN2345."));
        return;
    }
    if (!remote::TogetherSession::InviteChecks(invite)) {
        setBusy({}, tr("This invite has a typo: a letter is wrong, missing or swapped. Copy it again from the person "
                       "who sent it."));
        return;
    }
    if (AppPreferences::Instance().packsDirectory().isEmpty()) {
        setBusy({}, tr("Set the Packs folder first (File > Set packs folder)."));
        return;
    }
    session_.leave();
    reset();
    if (!lastSession_.isEmpty()) {
        lastSession_.clear();
        emit lastSessionChanged();
    }
    joining_ = true;
    setBusy(tr("Joining..."));
    session_.join(invite);
}

void TogetherLink::leave() {
    rememberSession();
    session_.leave();
    reset();
    setBusy({});
}

// A session left goes on for the others (an empty one for a few minutes): it can be joined again.
void TogetherLink::rememberSession() {
    if (session_.invite().isEmpty() || session_.status() != remote::TogetherSession::Status::Connected) return;
    lastSession_ = {{QStringLiteral("invite"), session_.invite()},
                    {QStringLiteral("name"), session_.name()},
                    {QStringLiteral("mapName"), session_.mapName()}};
    emit lastSessionChanged();
}

void TogetherLink::setFollowing(const QString &person) {
    if (person == following_) return;
    following_ = person;
    emit followingChanged();
}

QString TogetherLink::followingName() const {
    return following_.isEmpty() ? QString() : session_.personName(following_);
}

void TogetherLink::closeForEveryone() {
    session_.close();
}

void TogetherLink::sessionStatusChanged() {
    using Status = remote::TogetherSession::Status;
    const Status status = session_.status();
    // (a session that begins resets itself first: Idle then, on its way to Connecting)
    if (status == Status::Idle && (starting_ || joining_)) return;
    if (status == Status::Ended || status == Status::Idle) {
        const QString why = session_.message();
        starting_ = false;
        setFollowing({});
        // (a session that ended can't be joined again)
        if (status == Status::Ended && !lastSession_.isEmpty()) {
            lastSession_.clear();
            emit lastSessionChanged();
        }
        // (mapCheckOver_: its map is being built, or waits to be asked for)
        if (mapReady_ || joining_ || !mapKey_.isEmpty() || mapCheckOver_) reset();
        setBusy({}, why);
        return;
    }
    if (status != Status::Connected) return;
    if (busy_ == tr("Starting the session...") || busy_ == tr("Joining...")) setBusy({});
    if (starting_ && !scenario_.isEmpty() && session_.host()) {
        // started here: the map is this window's
        starting_ = false;
        mapReady_ = true;
        emit mapChanged();
        publishTimer_.start();
        publish();
        return;
    }
    if (!joining_ || session_.mapRunCode().isEmpty()) return;
    joining_ = false;
    rebuildMap(false);
}

void TogetherLink::buildMap() {
    if (mapQuestion_.isEmpty()) return;
    setMapQuestion({});
    rebuildMap(true);
}

// The session's map, rebuilt here from its run code and checked.
void TogetherLink::rebuildMap(bool large) {
    if (closing_) return;
    const QString code = session_.mapRunCode();
    const QString packs = AppPreferences::Instance().packsDirectory();
    setBusy(tr("Building the session's map..."));
    const quint64 generation = generation_;
    QPointer<TogetherLink> self(this);
    const auto over = mapCheckOver_ = std::make_shared<std::atomic<bool>>(false);
    QThread *const thread = NewBackgroundThread("building the session's map", [self, generation, code, packs, over, large] {
        const share::ParsedShareText parsed = share::ParseShareText(code.toStdString());
        QString error, path, mapKey, mapName;
        std::uint32_t seed = 0u;
        const std::size_t blocks = parsed.run.blockCount;
        const bool ask = !large && blocks > share::kLargeShareMapBlocks;
        if (parsed.problem || parsed.kind != share::ShareCodeKind::Run || !parsed.code.run) {
            error = QString::fromStdString(share::ShareCodeErrorMessage(parsed.problem));
            if (error.isEmpty()) error = tr("the session's map is not a run code");
        } else if (!ask) {
            const share::AppliedRun applied = share::ApplyMapCode(*parsed.code.run, packs.toStdString(),
                                                                  ShareMapsDirectory().toUtf8().toStdString(), over.get());
            if (applied.status != share::RunApplyStatus::Ready) error = QString::fromStdString(applied.message);
            path = QString::fromStdString(applied.scenarioPath);
            seed = applied.validationSeed;
            if (error.isEmpty()) {
                try {
                    const SearchSessionLocation map = SearchSessionStore::Identify(
                            SearchRequest{packs.toUtf8().toStdString(), path.toUtf8().toStdString()});
                    mapKey = map.mapKey;
                    mapName = PlainMapName(map.mapName);
                } catch (const std::exception &failure) {
                    error = FailureSentence(QString::fromUtf8(failure.what()));
                }
            }
        }
        QMetaObject::invokeMethod(qApp, [self, generation, path, seed, mapKey, mapName, error, ask, blocks] {
            if (self == nullptr || self->closing_ || generation != self->generation_) return;
            if (ask && error.isEmpty()) {
                // (as a pasted run code's: its host chose the map, not whoever joins)
                self->setBusy({});
                self->setMapQuestion(tr("The session's map has %1 blocks: building it here takes up to a minute and a "
                                        "few gigabytes of memory.")
                                             .arg(QLocale(QLocale::English).toString(static_cast<qint64>(blocks))));
                return;
            }
            self->mapRebuilt(path, seed, mapKey, mapName, error);
        }, Qt::QueuedConnection);
    });
    thread->start();
}

void TogetherLink::mapRebuilt(const QString &scenario, std::uint32_t seed, const QString &mapKey,
                              const QString &mapName, const QString &error) {
    if (!error.isEmpty()) {
        diagnostics::Log("together: the session's map: %s", qUtf8Printable(error));
        setBusy({}, tr("The session's map can't be built here: %1").arg(error));
        return;
    }
    scenario_ = scenario;
    mapSeed_ = seed;
    mapKey_ = mapKey;
    mapName_ = mapName;
    if (mapKey_ != session_.mapUid())
        diagnostics::Log("together: the session's map is %s here, %s for its host", qUtf8Printable(mapKey_),
                         qUtf8Printable(session_.mapUid()));
    mapReady_ = true;
    setBusy({});
    emit mapChanged();
    publishTimer_.start();
    publish();
    openMap();
}

void TogetherLink::openMap() {
    if (!mapReady_ || scenario_.isEmpty()) return;
    // a tab already on one of your TASes of the map: that tab (your TASes there are shared as they are)
    const TabSession *const shown = tabs_.current();
    if (shown != nullptr && shown->tas() != nullptr && shown->tas()->stored() && shown->tas()->mapKey() == mapKey_) return;
    for (int index = 0; index < tabs_.count(); ++index) {
        const TabSession *const tab = tabs_.tabAt(index);
        if (tab->tas() != nullptr && tab->tas()->stored() && tab->tas()->mapKey() == mapKey_) {
            tabs_.setCurrentIndex(index);
            return;
        }
    }
    // (the map only: an existing TAS of it opens as it is, the newest one chosen first)
    QVariantMap plan = planOf(mapName_, tr("the session's map"), {}, mapSeed_);
    const QVariantList tases = plan.value(QStringLiteral("tases")).toList();
    if (!tases.isEmpty()) plan.insert(QStringLiteral("defaultTas"), tases.last().toMap().value(QStringLiteral("id")));
    emit openPlan(plan);
}

// ---- what this window shares ----

void TogetherLink::watchTabs() {
    for (int index = 0; index < tabs_.count(); ++index) {
        SearchController *const controller = tabs_.tabAt(index)->controller();
        if (watched_.contains(controller)) continue;
        watched_.insert(controller);
        connect(controller, &QObject::destroyed, this, [this, controller] { watched_.remove(controller); });
        connect(controller, &SearchController::historyRowSaved, this,
                [this, controller](const QString &, const QString &directory, qint64 restart) {
                    historyRowSaved(controller, directory, static_cast<quint64>(restart));
                });
    }
}

qint64 TogetherLink::seedOf(const Tas *tas) {
    if (tas->validationSeed()) return static_cast<qint64>(*tas->validationSeed());
    const QString path = tas->scenarioPath();
    const auto known = seeds_.find(path);
    if (known != seeds_.end()) return known->second;
    // a replay's own seed (a map's: 0), read once
    qint64 seed = -1;
    try {
        const std::string utf8 = path.toUtf8().toStdString();
        auto bytes = ReadReplayFileUtf8(utf8, forevervalidator::ReplayIdentity{utf8});
        if (bytes) {
            auto content = forevervalidator::experimental::ReadScenarioContent({bytes.Value().data(), bytes.Value().size()});
            if (content) seed = static_cast<qint64>(content.Value().replay ? content.Value().validationSeed : 0u);
        }
    } catch (...) {
    }
    seeds_[path] = seed;
    return seed;
}

void TogetherLink::publish() {
    if (!mapReady_) return;
    std::vector<remote::TogetherTas> shared;
    const TabSession *const shown = tabs_.current();
    for (Tas *tas : tabs_.library().tasesForMap(mapKey_)) {
        remote::TogetherTas entry;
        entry.id = tas->id();
        entry.name = tas->name();
        entry.seed = seedOf(tas);
        // its tabs: their searches, their best, a setup (the shown tab's if it shows it)
        const SearchController *best = nullptr, *setup = nullptr;
        double perSecond = 0.0, attempts = 0.0;
        for (int index = 0; index < tabs_.count(); ++index) {
            const TabSession *const tab = tabs_.tabAt(index);
            if (tab->tas() != tas) continue;
            const SearchController *const controller = tab->controller();
            if (setup == nullptr || tab == shown) setup = controller;
            if (controller->running()) {
                entry.searching = true;
                perSecond += controller->attemptsPerSecond();
            }
            attempts += controller->attemptCount();
            const bool hasBest = !controller->bestInputsText().isEmpty() && !ResultOf(controller->liveRow()).isEmpty();
            if (hasBest && (best == nullptr || (controller->running() && !best->running()))) best = controller;
        }
        entry.attempts = static_cast<qint64>(attempts);
        entry.attemptsPerSecond = perSecond;
        if (best != nullptr) {
            entry.result = ResultOf(best->liveRow());
            entry.inputs = best->bestInputsText();
        } else {
            entry.inputs = tas->baseScript();   // (its base inputs: no result shown)
        }
        if (setup != nullptr) entry.settingsCode = SettingsCodeOf(*setup);
        shared.push_back(std::move(entry));
    }
    session_.setTases(shared);
    if (sharedCount_ != static_cast<int>(shared.size())) {
        sharedCount_ = static_cast<int>(shared.size());
        emit sharedChanged();
    }
    updateLent();
}

// The machines people lend here: how many of each person's are in this window's room, and whether a search on
// the session's map uses them (a search uses the machines there when it started).
void TogetherLink::updateLent() {
    if (remote_ == nullptr) return;
    QSet<QString> used;
    for (int index = 0; index < tabs_.count(); ++index) {
        const TabSession *const tab = tabs_.tabAt(index);
        if (tab->tas() == nullptr || tab->tas()->mapKey() != mapKey_) continue;
        for (const QString &device : tab->controller()->remoteDevices()) used.insert(device);
    }
    std::map<QString, remote::TogetherSession::Lent> lent;
    for (const auto &[worker, lender] : remote_->sessionMachines()) {
        if (lender.isEmpty()) continue;
        remote::TogetherSession::Lent &theirs = lent[lender];
        ++theirs.machines;
        if (used.contains(remote::RemoteSearch::SessionDevice(worker))) theirs.used = true;
    }
    session_.setLentMachines(lent);
}

void TogetherLink::historyRowSaved(SearchController *controller, const QString &directory, quint64 restart) {
    if (!mapReady_) return;
    const Tas *const tas = controller->tas();
    if (tas == nullptr || tas->mapKey() != mapKey_) return;
    const QVariantMap row = SearchSessionStore::Cycle(directory, restart);
    if (row.isEmpty()) return;
    remote::TogetherHistoryRow shared;
    shared.id = QFileInfo(directory).fileName() + QLatin1Char(':') + QString::number(restart);
    shared.tas = tas->id();
    shared.result = ResultOf(row);
    const FirstColumn first = FirstColumnOf(row);
    if (first.ok) {
        const auto last = lastMetric_.find(tas->id());
        if (last != lastMetric_.end()) shared.gain = FormatValue(first.kind, first.value - last->second, true);
        lastMetric_[tas->id()] = first.value;
    }
    shared.source = row.value(QStringLiteral("aborted")).toBool()
            ? tr("tab %1, restart %2, stopped").arg(controller->tabName()).arg(restart)
            : tr("tab %1, restart %2").arg(controller->tabName()).arg(restart);
    shared.at = QDateTime::currentMSecsSinceEpoch();
    shared.baseRevision = row.value(QStringLiteral("baseRevision"), -1).toInt();
    rows_[shared.id] = RowSource{directory, restart, tas->id()};
    session_.addHistory(shared);
}

bool TogetherLink::rowInputs(const QString &rowId, QString *inputs, qint64 *seed) {
    const auto source = rows_.find(rowId);
    if (source == rows_.end()) return false;
    const QVariantMap row = SearchSessionStore::Cycle(source->second.directory, source->second.restart);
    *inputs = SearchSessionStore::Inputs(source->second.directory, row.value(QStringLiteral("inputFile")).toString());
    const Tas *const tas = tabs_.findTas(source->second.tas);
    *seed = tas != nullptr ? seedOf(tas) : -1;
    return !inputs->isEmpty();
}

void TogetherLink::setPosition(const QString &tas, qint64 timeMs, const QVariantMap &camera) {
    if (!mapReady_) return;
    session_.setPosition({tas, timeMs, QJsonObject::fromVariantMap(camera)});
}

QVariantMap TogetherLink::positionOf(const QString &person) const {
    const std::optional<remote::TogetherPosition> position = session_.positionOf(person);
    if (!position) return {};
    return {{QStringLiteral("tas"), position->tas}, {QStringLiteral("time"), position->timeMs},
            {QStringLiteral("camera"), position->camera.toVariantMap()}};
}

// ---- branching ----

void TogetherLink::openRun(const QString &name, const QString &label, const QString &inputs, qint64 seed,
                           const QVariantMap &source) {
    if (!mapReady_ || scenario_.isEmpty()) {
        emit refused(tr("The session's map is not here yet."));
        return;
    }
    if (inputs.isEmpty()) {
        emit refused(tr("That TAS has no run yet."));
        return;
    }
    QVariantMap from = source;
    from.insert(QStringLiteral("together"), session_.name());
    emit openPlan(planOf(name, label, inputs,
                         seed >= 0 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(seed)) : mapSeed_, from));
}

void TogetherLink::branchBest(const QString &person, const QString &tas) {
    for (const remote::TogetherTas &theirs : session_.tasesOf(person)) {
        if (theirs.id != tas) continue;
        const QString who = session_.personName(person);
        openRun(tr("%1 from %2").arg(theirs.name, who),
                theirs.result.isEmpty() ? tr("%1's base run").arg(who) : tr("%1's best").arg(who), theirs.inputs,
                theirs.seed,
                {{QStringLiteral("person"), who}, {QStringLiteral("tasName"), theirs.name},
                 {QStringLiteral("result"), theirs.result}});
        return;
    }
    emit refused(tr("That TAS is no longer shared."));
}

void TogetherLink::branchHistory(const QString &person, const QString &rowId) {
    session_.askInputs(person, rowId);   // (inputsReceived opens it)
}

bool TogetherLink::copySettings(const QString &person, const QString &tas) {
    for (const remote::TogetherTas &theirs : session_.tasesOf(person)) {
        if (theirs.id != tas || theirs.settingsCode.isEmpty()) continue;
        copyText(theirs.settingsCode);
        const int characters = static_cast<int>(share::ShareTextCharacterCount(theirs.settingsCode.toStdString()));
        emit copied({{QStringLiteral("message"),
                      ShareCodes::CopiedMessage(tr("Settings code of %1's TAS %2").arg(session_.personName(person), theirs.name),
                                                characters)},
                     {QStringLiteral("overLimit"), characters > ShareCodes::kChatMessageLimit}});
        return true;
    }
    return false;
}

bool TogetherLink::useSettings(const QString &person, const QString &tas) {
    auto *const codes = qobject_cast<ShareCodes *>(tabs_.shareCodes());
    if (codes == nullptr) return false;
    for (const remote::TogetherTas &theirs : session_.tasesOf(person)) {
        if (theirs.id != tas || theirs.settingsCode.isEmpty()) continue;
        return codes->readText(theirs.settingsCode, tr("%1's TAS %2").arg(session_.personName(person), theirs.name));
    }
    return false;
}

void TogetherLink::copyInvite() {
    if (session_.invite().isEmpty()) return;
    copyText(session_.invite());
    emit copied({{QStringLiteral("message"),
                  tr("Invite copied. Whoever pastes it in TAS together joins the session.")},
                 {QStringLiteral("overLimit"), false}});
}

void TogetherLink::copyText(const QString &text) {
    if (QClipboard *const clipboard = QGuiApplication::clipboard()) clipboard->setText(text);
}

QStringList TogetherLink::settingsLines(const QString &code) const {
    QStringList lines;
    if (code.isEmpty()) return lines;
    const share::ParsedShareText parsed = share::ParseShareText(code.toStdString());
    if (parsed.problem || parsed.kind != share::ShareCodeKind::Settings) return lines;
    for (const std::string &line : parsed.settings.lines) lines << QString::fromStdString(line);
    return lines;
}

QVariantList TogetherLink::runOutline(const QString &person, const QString &tas, int maxPoints) const {
    QVariantList points;
    const auto car = cars_.find(person);
    if (car == cars_.end() || car->second.tas != tas || car->second.frames.empty() || maxPoints < 2) return points;
    const std::vector<viewer::RaceViewerFrame> &frames = car->second.frames;
    const std::size_t step = std::max<std::size_t>(1, frames.size() / static_cast<std::size_t>(maxPoints));
    for (std::size_t index = 0; index < frames.size(); index += step) {
        points << frames[index].position.x() << frames[index].position.z();
    }
    points << frames.back().position.x() << frames.back().position.z();
    return points;
}

// ---- others' cars ----

// Each person's car is the run of the TAS they look at (else their first TAS with a run), simulated here once
// per run, one at a time.
void TogetherLink::updateCars() {
    if (closing_ || !mapReady_ || !AppPreferences::Instance().togetherCars() || !simulating_.isEmpty()) return;
    const QString packs = AppPreferences::Instance().packsDirectory();
    const auto *people = static_cast<remote::TogetherListModel *>(session_.people());
    for (int row = 0; row < people->count(); ++row) {
        const QVariantMap person = people->get(row);
        if (person.value(QStringLiteral("isYou")).toBool()) continue;
        const QString id = person.value(QStringLiteral("id")).toString();
        const std::vector<remote::TogetherTas> theirs = session_.tasesOf(id);
        const remote::TogetherTas *shown = nullptr;
        const QString looking = person.value(QStringLiteral("positionTas")).toString();
        for (const remote::TogetherTas &tas : theirs) {
            if (tas.inputs.isEmpty()) continue;
            if (tas.id == looking) {
                shown = &tas;
                break;
            }
            if (shown == nullptr) shown = &tas;
        }
        Car &car = cars_[id];
        if (shown == nullptr) {
            if (!car.frames.empty()) {
                cars_.erase(id);
                showCars();
            }
            continue;
        }
        const QString name = QStringLiteral("%1: %2").arg(person.value(QStringLiteral("name")).toString(), shown->name);
        if (car.tas == shown->id && car.inputs == shown->inputs && car.seed == shown->seed) {
            if (car.name != name) {
                car.name = name;
                showCars();
            }
            continue;
        }
        // simulate this one, then look again
        simulating_ = id;
        const QString inputs = shown->inputs, tas = shown->id, scenario = scenario_;
        const qint64 seed = shown->seed;
        const std::optional<std::uint32_t> seedValue =
                seed >= 0 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(seed)) : mapSeed_;
        const quint64 generation = generation_;
        QPointer<TogetherLink> self(this);
        QThread *const thread = NewBackgroundThread("simulating a person's car",
                                                     [self, generation, id, tas, name, inputs, seed, seedValue, packs, scenario] {
            QString error;
            std::vector<viewer::RaceViewerFrame> frames =
                    viewer::SimulateRunFrames(packs, scenario, seedValue, inputs, kCarLimitMs, nullptr, &error);
            QMetaObject::invokeMethod(qApp, [self, generation, id, tas, name, inputs, seed, error,
                                             frames = std::move(frames)]() mutable {
                if (self == nullptr || generation != self->generation_) return;
                self->simulating_.clear();
                if (!error.isEmpty()) diagnostics::Log("together: %s's car: %s", qUtf8Printable(id), qUtf8Printable(error));
                if (self->session_.personName(id).isEmpty()) {
                    self->cars_.erase(id);
                } else {
                    Car &car = self->cars_[id];
                    car = Car{tas, name, inputs, seed, std::move(frames)};
                }
                self->showCars();
                self->updateCars();
            }, Qt::QueuedConnection);
        });
        thread->start();
        return;
    }
}

void TogetherLink::showCars() {
    std::vector<viewer::RaceViewerGhost> ghosts;
    if (AppPreferences::Instance().togetherCars()) {
        for (const auto &[person, car] : cars_)
            if (!car.frames.empty()) ghosts.push_back({QStringLiteral("together:") + person, car.name, car.frames});
    }
    tabs_.setExtraGhosts(mapKey_, std::move(ghosts));
}

}  // namespace forevertas::app
