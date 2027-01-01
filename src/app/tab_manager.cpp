#include "app/tab_manager.h"

#include "app/app_settings.h"
#include "app/file_writer.h"
#include "app/gbx_file.h"

#include "app/attempt_preview.h"
#include "app/background_threads.h"
#include "app/setup_library.h"
#include "app/share_codes.h"

#include "app/app_preferences.h"
#include "app/autorestart_options.h"
#include "app/compute_shares.h"
#include "app/remote/remote_search.h"
#include "app/search_diagnostic.h"
#include "app/search_session_store.h"
#include "diagnostics/diagnostics_log.h"
#include "mutations/replay_input_script.h"
#include "viewer/map_identity.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QUuid>
#include <QCoreApplication>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace forevertas::app {
namespace {

QString NewTabId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

// "A01-Race" for "A01-Race.Replay.Gbx".
QString NameFromFile(const QString &path) {
    QString name = QFileInfo(path).fileName();
    for (const char *suffix : {".Replay.Gbx", ".Challenge.Gbx", ".Map.Gbx", ".Gbx"}) {
        if (name.endsWith(QLatin1String(suffix), Qt::CaseInsensitive)) {
            name.chop(static_cast<qsizetype>(qstrlen(suffix)));
            break;
        }
    }
    return name.isEmpty() ? QStringLiteral("TAS") : name;
}

struct OpenedFile {
    QString path;
    QString mapKey;
    QString mapName;
    bool hasInputs = false;
    QString inputs;
    QString error;
};

OpenedFile ReadFile(const QString &packs, const QString &path) {
    OpenedFile opened;
    opened.path = path;
    try {
        SearchRequest request{packs.toUtf8().toStdString(), path.toUtf8().toStdString()};
        const SearchSessionLocation map = SearchSessionStore::Identify(request);
        opened.mapKey = map.mapKey;
        opened.mapName = PlainMapName(map.mapName);
        if (ReadGbxFileKind(path) == GbxFileKind::Replay) {
            opened.inputs = QString::fromStdString(ExtractReplayInputScript(
                    packs.toUtf8().toStdString(), path.toUtf8().toStdString()));
            opened.hasInputs = !opened.inputs.trimmed().isEmpty();
        }
    } catch (const std::exception &error) {
        opened.error = QString::fromUtf8(error.what());
    } catch (...) {
        opened.error = QStringLiteral("The file cannot be read.");
    }
    return opened;
}

// Nothing of the tab's runs any more: it can be destroyed without waiting.
bool SessionIdle(const TabSession &session) {
    return !session.controller()->running() && session.controller()->shutdownReady() &&
            session.viewer()->shutdownReady();
}

}  // namespace

TabManager::TabManager(TasLibrary &library, QObject *parent) : QAbstractListModel(parent), library_(library) {
    connect(&library_, &TasLibrary::saveFailed, this, &TabManager::refused);
    shareCodes_ = new ShareCodes(*this, this);
    setups_ = new SetupLibrary(*this, this);
    attemptPreview_ = new AttemptPreview(this);
    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(500);
    connect(&saveTimer_, &QTimer::timeout, this, &TabManager::save);
    saveRetryTimer_.setSingleShot(true);
    saveRetryTimer_.setInterval(5000);
    connect(&saveRetryTimer_, &QTimer::timeout, this, &TabManager::save);
    ghostTimer_.setSingleShot(true);
    ghostTimer_.setInterval(400);
    connect(&ghostTimer_, &QTimer::timeout, this, &TabManager::updateGhosts);
    connect(&AppPreferences::Instance(), &AppPreferences::tabGhostsChanged, this, &TabManager::updateGhosts);
    AppPreferences &preferences = AppPreferences::Instance();
    connect(&preferences, &AppPreferences::cpuWorkerCountChanged, this, &TabManager::updateCpuCapacity);
    connect(&preferences, &AppPreferences::packsDirectoryChanged, this, &TabManager::updateRemote);
    // Another results folder: the tabs are saved there from now on.
    connect(&preferences, &AppPreferences::resultsSavingChanged, this, &TabManager::scheduleSave);
    connect(&library_, &TasLibrary::tasChanged, this, [this](Tas *tas) {
        for (TabSession *session : tabs_) {
            if (session->tas() == tas) refreshRow(session);
        }
        updateHistoryMap();
    });
    updateCpuCapacity();
    history_ = new HistoryModel(this, &library_, this);
}

TabManager::~TabManager() {
    delete history_;
    history_ = nullptr;
    flush();
    for (TabSession *session : tabs_) delete session;
    tabs_.clear();
}

QString TabManager::TabsFile() {
    return SearchSessionStore::Root() + QStringLiteral("/tabs.json");
}

TabManager::SavedTab TabManager::ReadSavedActiveTab() {
    QFile file(TabsFile());
    const QVariantMap saved = file.open(QIODevice::ReadOnly)
            ? QJsonDocument::fromJson(file.readAll()).object().toVariantMap() : QVariantMap{};
    const QString activeId = saved.value(QStringLiteral("activeTab")).toString();
    SavedTab tab;
    for (const QVariant &value : saved.value(QStringLiteral("tabs")).toList()) {
        const QVariantMap record = value.toMap();
        if (record.value(QStringLiteral("id")).toString() != activeId) continue;
        tab.setup = record.value(QStringLiteral("setup")).toMap();
        TasLibrary library;
        if (const Tas *tas = library.load(record.value(QStringLiteral("mapKey")).toString(),
                                          record.value(QStringLiteral("tasId")).toString())) {
            tab.scenarioPath = tas->scenarioPath();
            tab.baseScript = tas->baseScript();
        } else {
            const QVariantMap draft = record.value(QStringLiteral("draft")).toMap();
            tab.scenarioPath = draft.value(QStringLiteral("scenarioPath")).toString();
            tab.baseScript = draft.value(QStringLiteral("baseScript")).toString();
        }
    }
    return tab;
}

void TabManager::updateCpuCapacity() {
    const std::optional<std::uint32_t> threads = AppPreferences::Instance().cpuThreads();
    ComputeShares::Instance().setCpuCapacity(threads ? *threads : DefaultCpuWorkerCount());
}

void TabManager::restore() {
    restoring_ = true;
    QJsonObject found;
    QString putAside;
    const SavedTabs::Read read = savedTabs_->read(TabsFile(), found, &putAside);
    FileWriter::Instance().run([path = TabsFile()] { SavedTabs::RemoveUnfinished(path); });
    const QString folder = QDir::toNativeSeparators(SearchSessionStore::Root());
    if (read == SavedTabs::Read::Unreadable) {
        startNotice_ = QStringLiteral("Your saved tabs in %1 could not be read. Your TASes are still in the TASes list.").arg(folder);
        if (!putAside.isEmpty())
            startNotice_ += QStringLiteral(" The file was kept as %1.").arg(QFileInfo(putAside).fileName());
    } else if (AppPreferences::Instance().resultsFolderChosen() &&
               qEnvironmentVariableIsEmpty("FOREVERTAS_AUTORESTARTS_ROOT") && !QFileInfo::exists(SearchSessionStore::Root())) {
        diagnostics::Log("tabs: the results folder %s is not there", qUtf8Printable(SearchSessionStore::Root()));
        startNotice_ = QStringLiteral(
                "The results folder %1 was not found, so the tabs and TASes saved in it are not shown. "
                "If it is on a drive that is not connected, connect it and start ForeverTAS again.").arg(folder);
    }
    const QVariantMap saved = found.toVariantMap();
    const QString activeId = saved.value(QStringLiteral("activeTab")).toString();
    int active = 0;
    for (const QVariant &value : saved.value(QStringLiteral("tabs")).toList()) {
        const QVariantMap record = value.toMap();
        const QString id = record.value(QStringLiteral("id")).toString();
        if (id.isEmpty() || indexOf(id) >= 0) continue;
        Tas *tas = library_.load(record.value(QStringLiteral("mapKey")).toString(),
                                 record.value(QStringLiteral("tasId")).toString());
        addTab(count(), id, record.value(QStringLiteral("setup")).toMap(), tas,
               record.value(QStringLiteral("name")).toString(), record.value(QStringLiteral("view")).toMap(),
               record.value(QStringLiteral("draft")).toMap());
        tabs_.back()->setCopyNumber(record.value(QStringLiteral("copy")).toInt());
        if (id == activeId) active = count() - 1;
    }
    restoring_ = false;
    if (tabs_.empty()) {
        addTab(0, NewTabId(), {}, nullptr);
        active = 0;
    }
    importSearchSetupOf03();
    setCurrentIndex(active);
    // every tab ready: their maps load one after the other, the active
    // tab's first
    for (TabSession *session : tabs_) session->loadMap();
    diagnostics::Log("tabs: %d reopened", count());
}

void TabManager::addStartNotice(const QString &notice) {
    if (notice.isEmpty()) return;
    if (!startNotice_.isEmpty()) startNotice_ += QStringLiteral("\n\n");
    startNotice_ += notice;
}

void TabManager::tellStartNotice() {
    if (!startNotice_.isEmpty()) emit refused(std::exchange(startNotice_, {}));
}

TabSession *TabManager::addTab(int position, const QString &id, const QVariantMap &setup, Tas *tas,
                               const QString &name, const QVariantMap &view, const QVariantMap &draft) {
    position = std::clamp(position, 0, count());
    TabSession *session = nullptr;
    if (tas == nullptr) {
        // a tab with no map yet: a TAS of its own, saved once it has a map
        Tas *const scratch = scratchTas(id, draft);
        session = new TabSession(id, setup, scratch, this);
        scratch->setParent(session);
        // The library reports changes to stored TASes. A draft can also learn
        // its map key, asynchronously, without being saved or changing tabs.
        connect(scratch, &Tas::mapChanged, session, [this, session, scratch] {
            if (session->tas() == scratch && !scratch->stored()) refreshRow(session);
        });
    } else {
        session = new TabSession(id, setup, tas, this);
    }
    if (!name.isEmpty()) session->setCustomName(name);
    if (!view.isEmpty()) session->setViewState(view);
    if (remote_ != nullptr) session->controller()->setRemoteSearch(nullptr);
    connect(session, &TabSession::changed, this, &TabManager::scheduleSave);
    connect(session, &TabSession::nameChanged, this, [this, session] { refreshRow(session); });
    connect(session, &TabSession::tasChanged, this, [this, session] {
        refreshRow(session);
        updateSharedDevices();
    });
    SearchController *const controller = session->controller();
    connect(controller, &SearchController::runningChanged, this, [this] {
        emit searchingChanged();
        updateRemote();
    });
    connect(controller, &SearchController::replayPathChanged, this, [this, session] { adoptIfMapped(session); });
    connect(controller, &SearchController::historySessionCreated, this, &TabManager::historySessionCreated);
    connect(controller, &SearchController::historyRowSaved, this, &TabManager::historyRowSaved);
    connect(controller, &SearchController::resultSaveProblem, this, &TabManager::refused);
    // its run, a ghost in the other tabs on its map
    const auto ghostsMoved = [this] {
        if ((AppPreferences::Instance().tabGhosts() || !extraGhosts_.empty()) && !ghostTimer_.isActive())
            ghostTimer_.start();
    };
    connect(session->viewer(), &viewer::RaceViewerController::trajectoriesChanged, this, ghostsMoved);
    connect(session->viewer(), &viewer::RaceViewerController::stateChanged, this, ghostsMoved);
    connect(session->viewer(), &viewer::RaceViewerController::stateChanged, this, &TabManager::updateMapKeys);
    // History saved by 0.3 is found by the map's old key, known once a viewer has read the map
    connect(session->viewer(), &viewer::RaceViewerController::stateChanged, this, [this, session] {
        if (history_ == nullptr || session != current() || history_->mapKey().isEmpty() ||
            history_->legacyKeyKnown() || viewer::LegacyMapKey(history_->mapKey()).isEmpty())
            return;
        history_->reload();
    });
    beginInsertRows({}, position, position);
    tabs_.insert(tabs_.begin() + position, session);
    endInsertRows();
    updateMapKeys();
    if (current_ >= position && current_ >= 0) ++current_;
    emit countChanged();
    scheduleSave();
    return session;
}

Tas *TabManager::scratchTas(const QString &tabId, const QVariantMap &draft) {
    auto *const tas = new Tas(Tas::NewId());
    tas->setBase(draft.value(QStringLiteral("baseScript")).toString(),
                 {QStringLiteral("start"), tabId, {}, {}, {}});
    const QString scenario = draft.value(QStringLiteral("scenarioPath")).toString();
    if (!scenario.isEmpty()) tas->setMap(scenario, {}, {});
    return tas;
}

void TabManager::adoptIfMapped(TabSession *session) {
    Tas *const tas = session->tas();
    if (tas == nullptr || tas->stored() || tas->mapKey().isEmpty()) return;
    tas->initialize(NameFromFile(tas->scenarioPath()), {});
    tas->setDefaultSetup(session->setup()->values());
    library_.adopt(tas);
    refreshRow(session);
    scheduleSave();
}

QHash<int, QByteArray> TabManager::roleNames() const {
    return {{SessionRole, "session"}, {TabIdRole, "tabId"}, {NameRole, "name"},
            {TasNameRole, "tasName"}, {MapNameRole, "mapName"}};
}

int TabManager::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : count();
}

QVariant TabManager::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= count()) return {};
    TabSession *const session = tabs_[static_cast<std::size_t>(index.row())];
    const Tas *const tas = session->tas();
    switch (role) {
    case SessionRole: return QVariant::fromValue(session);
    case TabIdRole: return session->id();
    case Qt::DisplayRole:
    case NameRole: return session->name();
    case TasNameRole: return tas != nullptr && tas->stored() ? tas->name() : QString();
    case MapNameRole: return tas != nullptr ? tas->mapName() : QString();
    default: return {};
    }
}

void TabManager::refreshRow(TabSession *session) {
    const int row = indexOf(session->id());
    if (row >= 0) emit dataChanged(index(row), index(row));
    if (session == current()) updateHistoryMap();
}

TabSession *TabManager::current() const {
    return tabAt(current_);
}

TabSession *TabManager::tabAt(int index) const {
    return index >= 0 && index < count() ? tabs_[static_cast<std::size_t>(index)] : nullptr;
}

int TabManager::indexOf(const QString &tabId) const {
    for (int index = 0; index < count(); ++index) {
        if (tabs_[static_cast<std::size_t>(index)]->id() == tabId) return index;
    }
    return -1;
}

int TabManager::searchingCount() const {
    return static_cast<int>(std::count_if(tabs_.begin(), tabs_.end(), [](const TabSession *session) {
        return session->controller()->running();
    }));
}

void TabManager::setCurrentIndex(int index) {
    if (index < 0 || index >= count()) return;
    TabSession *const next = tabs_[static_cast<std::size_t>(index)];
    TabSession *const previous = current();
    if (previous == next && current_ == index) return;
    if (previous != nullptr && previous != next) emit leavingCurrent();
    if (previous != nullptr && previous != next) previous->setActive(false);
    current_ = index;
    next->setActive(true);
    next->loadMap();
    updateRemote();
    updateGhosts();
    updateHistoryMap();
    emit currentChanged();
    scheduleSave();
}

void TabManager::updateHistoryMap() {
    if (history_ == nullptr) return;
    const TabSession *const shown = current();
    const Tas *const tas = shown != nullptr ? shown->tas() : nullptr;
    history_->setMapKey(tas != nullptr ? tas->mapKey() : QString());
}

int TabManager::newTab() {
    if (current() != nullptr) emit leavingCurrent();
    const QVariantMap setup = current() != nullptr ? current()->setup()->values() : QVariantMap{};
    const int position = current_ + 1;
    addTab(position, NewTabId(), setup, nullptr);
    setCurrentIndex(position);
    return position;
}

int TabManager::duplicateTab(int index) {
    TabSession *const source = tabAt(index);
    if (source == nullptr) return -1;
    emit leavingCurrent();
    Tas *const tas = source->tas();
    // a saved TAS: a TAS of its own, branched from its base (a second tab on
    // the same TAS opens from the TASes panel)
    Tas *const branch = tas != nullptr && tas->stored() ? library_.branch(tas, -1, {}) : nullptr;
    addTab(index + 1, NewTabId(), source->setup()->values(), branch, source->customName(),
           source->viewState(),
           branch != nullptr || tas == nullptr ? QVariantMap{}
                                               : QVariantMap{{QStringLiteral("baseScript"), tas->baseScript()},
                                                             {QStringLiteral("scenarioPath"), tas->scenarioPath()}});
    distinguish(tabAt(index + 1));
    setCurrentIndex(index + 1);
    return index + 1;
}

void TabManager::distinguish(TabSession *session) {
    if (session == nullptr || session->tas() == nullptr || !session->tas()->stored()) return;
    const auto taken = [this, session](const QString &name) {
        return std::any_of(tabs_.begin(), tabs_.end(), [session, &name](const TabSession *other) {
            return other != session && other->name() == name;
        });
    };
    if (!taken(session->name())) return;
    const QString custom = session->customName();
    for (int number = 2;; ++number) {
        if (!custom.isEmpty()) {
            const QString candidate = QStringLiteral("%1 (%2)").arg(custom).arg(number);
            if (taken(candidate)) continue;
            session->setCustomName(candidate);
            return;
        }
        session->setCopyNumber(number);
        if (!taken(session->name())) return;
    }
}

void TabManager::closeTab(int index) {
    TabSession *const session = tabAt(index);
    if (session == nullptr) return;
    const bool wasCurrent = index == current_;
    if (wasCurrent) emit leavingCurrent();
    session->setActive(false);
    beginRemoveRows({}, index, index);
    tabs_.erase(tabs_.begin() + index);
    endRemoveRows();
    updateMapKeys();
    if (index < current_ || (wasCurrent && current_ >= count())) --current_;
    emit countChanged();
    // Whatever the tab has in flight (its map loading, its inputs being
    // read, its base evaluated, a preview) ends before the session goes: its
    // destructor waits for it, on the window's thread. A stopped search can
    // still deliver its best, so its controller is shut down once it ended.
    SearchController *const controller = session->controller();
    controller->leaveTab();
    session->viewer()->requestShutdown();
    if (controller->running()) controller->stopSearch();
    else controller->requestShutdown();
    if (SessionIdle(*session)) {
        session->deleteLater();
    } else {
        const bool startDrain = closing_.empty();
        closing_.push_back(session);
        if (startDrain) QTimer::singleShot(0, this, &TabManager::retireClosedTabs);
    }
    diagnostics::Log("tabs: closed one, %d left", count());
    if (tabs_.empty()) {
        current_ = -1;
        addTab(0, NewTabId(), session->setup()->values(), nullptr);
        setCurrentIndex(0);
        return;
    }
    if (wasCurrent) {
        const int next = std::clamp(index, 0, count() - 1);
        current_ = -1;
        setCurrentIndex(next);
    } else {
        emit currentChanged();
        // its ghost leaves the tab shown
        updateGhosts();
    }
    emit searchingChanged();
    scheduleSave();
}

void TabManager::retireClosedTabs() {
    // All close requests use a single short-lived timer. No polling in normal
    // use, and never wait for a worker on the window thread.
    closing_.erase(std::remove_if(closing_.begin(), closing_.end(),
                                  [](const QPointer<TabSession> &s) { return s.isNull(); }),
                   closing_.end());
    for (const QPointer<TabSession> &s : closing_) {
        if (!s->controller()->running()) s->controller()->requestShutdown();   // idempotent
        if (SessionIdle(*s)) s->deleteLater();  // idempotent; keep the TAS guarded until destruction
    }
    if (!closing_.empty()) QTimer::singleShot(16, this, &TabManager::retireClosedTabs);
}

void TabManager::moveTab(int from, int to) {
    if (from < 0 || from >= count() || to < 0 || to >= count() || from == to) return;
    TabSession *const active = current();
    if (!beginMoveRows({}, from, from, {}, to > from ? to + 1 : to)) return;
    TabSession *const moved = tabs_[static_cast<std::size_t>(from)];
    tabs_.erase(tabs_.begin() + from);
    tabs_.insert(tabs_.begin() + to, moved);
    endMoveRows();
    current_ = indexOf(active->id());
    emit currentChanged();
    scheduleSave();
}

void TabManager::renameTab(int index, const QString &name) {
    if (TabSession *session = tabAt(index)) session->setCustomName(name);
}

void TabManager::nextTab() {
    if (count() > 1) setCurrentIndex((current_ + 1) % count());
}

void TabManager::previousTab() {
    if (count() > 1) setCurrentIndex((current_ + count() - 1) % count());
}

bool TabManager::saveSetupToTas(int index) {
    TabSession *const session = tabAt(index);
    if (session == nullptr || session->tas() == nullptr || !session->tas()->stored()) return false;
    session->tas()->setDefaultSetup(session->setup()->values());
    diagnostics::Log("TAS %s: default setup from tab %s", qUtf8Printable(session->tas()->name()),
                     qUtf8Printable(session->name()));
    return true;
}

QObject *TabManager::tasList(const QString &mapKey) {
    auto *const model = new TasListModel(library_);
    model->setMapKey(mapKey);
    QQmlEngine::setObjectOwnership(model, QQmlEngine::JavaScriptOwnership);
    return model;
}

Tas *TabManager::findTas(const QString &tasId) const {
    return library_.find(tasId);
}

int TabManager::showTas(Tas *tas, bool newTab, TabSession *into, bool show) {
    if (tas == nullptr) return -1;
    TabSession *const active = into != nullptr ? into : current();
    if (!newTab && active != nullptr) {
        const int at = indexOf(active->id());
        if (active->tas() == tas) {
            active->loadMap();   // (only when the map is to be read again)
            return at;
        }
        if (active == current()) emit leavingCurrent();
        Tas *const previous = active->tas();
        if (!active->controller()->setTas(tas)) {
            emit refused(QStringLiteral("This tab is searching: stop it first, or open the TAS in a new tab."));
            return -1;
        }
        if (previous != nullptr && !previous->stored()) previous->deleteLater();
        distinguish(active);
        active->loadMap();
        return at;
    }
    if (show && active != nullptr) emit leavingCurrent();
    const QVariantMap setup = !tas->defaultSetup().isEmpty() ? tas->defaultSetup()
            : active != nullptr ? active->setup()->values() : QVariantMap{};
    const int position = active != nullptr ? indexOf(active->id()) + 1 : 0;
    TabSession *const session = addTab(position, NewTabId(), setup, tas);
    distinguish(session);
    if (!show) {
        // in the background: its map loads like a reopened tab's
        session->loadMap();
        return position;
    }
    setCurrentIndex(position);
    return position;
}

int TabManager::openTas(const QString &tasId, bool newTab) {
    return showTas(findTas(tasId), newTab);
}

QString TabManager::newTasFromStart(const QString &tasId, const QString &name, bool newTab) {
    const Tas *const source = findTas(tasId);
    if (source == nullptr) return {};
    TasLibrary::NewTas values;
    values.mapKey = source->mapKey();
    values.mapName = source->mapName();
    values.scenarioPath = source->scenarioPath();
    values.name = name.trimmed().isEmpty() ? source->mapName() : name;
    values.defaultSetup = source->defaultSetup();
    if (const TabSession *active = current()) {
        values.tabId = active->id();
        values.tabName = active->name();
    }
    Tas *const tas = library_.create(values);
    showTas(tas, newTab);
    return tas->id();
}

QString TabManager::branchTas(const QString &tasId, qint64 atMs, const QString &name, bool newTab) {
    Tas *const tas = library_.branch(findTas(tasId), atMs, name);
    if (tas == nullptr) return {};
    showTas(tas, newTab);
    return tas->id();
}

QString TabManager::newTasFromHistory(const QString &sessionDirectory, qint64 restart, const QString &name,
                                      bool newTab, bool show) {
    QString error;
    Tas *const tas = library_.fromHistory(sessionDirectory, restart, name, &error);
    if (tas == nullptr) {
        emit refused(error);
        return {};
    }
    showTas(tas, newTab, nullptr, show || !newTab);
    return tas->id();
}

TabSession *TabManager::openHistoryCopy(const TasLibrary::NewTas &checked) {
    if (checked.kind != QLatin1String("history") || checked.mapKey.isEmpty() ||
        checked.scenarioPath.isEmpty() || checked.baseScript.isEmpty()) return nullptr;
    auto *const copy = library_.create(checked);
    const int newIndex = showTas(copy, true);
    auto *const opened = tabAt(newIndex);
    return opened && opened->tas() == copy ? opened : nullptr;
}

QString TabManager::freeTasName(const QString &mapKey, const QString &name) {
    return library_.freeName(mapKey, name);
}

bool TabManager::renameTas(const QString &tasId, const QString &name) {
    Tas *const tas = findTas(tasId);
    if (tas == nullptr || name.trimmed().isEmpty()) return false;
    tas->setName(name);
    return tas->name() == name.trimmed();
}

bool TabManager::deleteTas(const QString &tasId) {
    Tas *const tas = findTas(tasId);
    if (tas == nullptr) return false;
    for (const TabSession *session : tabs_) {
        if (session->tas() == tas && session->controller()->running()) {
            emit refused(QStringLiteral("A tab on this TAS is searching: stop it first."));
            return false;
        }
    }
    for (const QPointer<TabSession> &session : closing_) {
        if (session && session->tas() == tas) {
            emit refused(QStringLiteral("A tab on this TAS is still stopping: try again when it has closed."));
            return false;
        }
    }
    for (int index = count() - 1; index >= 0; --index) {
        if (tabs_[static_cast<std::size_t>(index)]->tas() == tas) closeTab(index);
    }
    // (a tab with work in flight, its map loading for one, is destroyed once
    // that is over, and uses its TAS until then)
    std::vector<QObject *> users;
    for (const QPointer<TabSession> &session : closing_) {
        if (session && session->tas() == tas) users.push_back(session.data());
    }
    return library_.remove(tasId, users);
}

QVariantList TabManager::tabsOfTas(const QString &tasId) const {
    QVariantList result;
    for (int index = 0; index < count(); ++index) {
        const TabSession *const session = tabs_[static_cast<std::size_t>(index)];
        if (session->tas() != nullptr && session->tas()->id() == tasId)
            result.append(QVariantMap{{QStringLiteral("tabId"), session->id()},
                                      {QStringLiteral("name"), session->name()},
                                      {QStringLiteral("index"), index},
                                      {QStringLiteral("searching"), session->controller()->running()}});
    }
    return result;
}

QVariantList TabManager::historySessions(const QString &mapKey, const QString &tasId) const {
    QVariantList result;
    for (const QVariant &session : SearchSessionStore::SessionsForMap(mapKey)) {
        if (tasId.isEmpty() || session.toMap().value(QStringLiteral("tasId")).toString() == tasId)
            result.append(session);
    }
    return result;
}

QVariantList TabManager::historyRows(const QString &sessionDirectory) const {
    return SearchSessionStore::Cycles(sessionDirectory);
}

QString TabManager::tasBaseAt(const QString &tasId, int revision) const {
    return library_.baseAt(findTas(tasId), revision);
}

bool TabManager::restoreTasRevision(const QString &tasId, int revision) {
    Tas *const tas = findTas(tasId);
    const QString inputs = library_.baseAt(tas, revision);
    if (tas == nullptr || inputs.isEmpty() || revision == tas->baseRevision()) return false;
    Tas::BaseChange change;
    change.kind = QStringLiteral("restore");
    change.source = {{QStringLiteral("revision"), revision}};
    tas->setBase(inputs, change);
    return true;
}

void TabManager::prepareOpen(const QString &path) {
    planFileOpen(path, [this,path](const QVariantMap &plan, const QString &reason) {
        if (reason.isEmpty()) emit openReady(plan);
        else emit openFailed(path, reason);
    });
}

void TabManager::planFileOpen(const QString &path, FilePlanReady ready, bool offerExisting) {
    // an input script is no replay: say what to do with it rather than a decoding error
    if (const QString script = InputScriptFileMessage(path); !script.isEmpty()) {
        QTimer::singleShot(0, this, [ready = std::move(ready), script] { ready({}, script); });
        return;
    }
    const QString packs = AppPreferences::Instance().packsDirectory();
    if (packs.isEmpty()) {
        QTimer::singleShot(0,this,[ready=std::move(ready)] {
            ready({},QStringLiteral("Set the packs folder first (File > Set packs folder)."));
        });
        return;
    }
    auto *const watcher=new QFutureWatcher<OpenedFile>(this);
    connect(watcher,&QFutureWatcher<OpenedFile>::finished,this,[this,watcher,ready=std::move(ready),offerExisting] {
        const auto opened=watcher->result();
        watcher->deleteLater();
        if (!opened.error.isEmpty()) {
            diagnostics::Log("open %s failed: %s",qUtf8Printable(opened.path),qUtf8Printable(opened.error));
            ready({},FailureSentence(opened.error));
            return;
        }
        QVariantMap plan{{QStringLiteral("path"),opened.path},
                         {QStringLiteral("mapKey"),opened.mapKey},
                         {QStringLiteral("mapName"),opened.mapName},
                         {QStringLiteral("name"),NameFromFile(opened.path)},
                         {QStringLiteral("hasInputs"),opened.hasInputs},
                         {QStringLiteral("inputs"),opened.inputs}};
        if (offerExisting) {
            const TabSession *const active=current();
            const bool stored=active && active->tas() && active->tas()->stored();
            plan.insert(QStringLiteral("tases"),tasChoices(opened.mapKey,opened.path,std::nullopt,opened.hasInputs));
            plan.insert(QStringLiteral("activeTabEmpty"),!stored);
            plan.insert(QStringLiteral("activeTabSearching"),active && active->controller()->running());
            plan.insert(QStringLiteral("activeTasId"),stored ? active->tas()->id() : QString());
        }
        ready(plan,{});
    });
    watcher->setFuture(QtConcurrent::run([packs,path] { return ReadFile(packs,path); }));
}

int TabManager::openPreparedNewTab(const QVariantMap &plan) {
    if (plan.value(QStringLiteral("path")).toString().isEmpty() ||
        plan.value(QStringLiteral("mapKey")).toString().isEmpty() ||
        !plan.value(QStringLiteral("hasInputs")).toBool() ||
        plan.value(QStringLiteral("inputs")).toString().isEmpty()) return -1;
    return openPlan(plan,QStringLiteral("new"),true,current(),false);
}

int TabManager::openPrepared(const QVariantMap &plan, const QString &tasChoice, bool newTab) {
    return openPlan(plan, tasChoice, newTab, current());
}

bool TabManager::openAsRemembered(const QVariantMap &plan) {
    const QString answer = AppPreferences::Instance().answer(QStringLiteral("openRun"));
    if (!answer.contains(QLatin1Char('-'))) return false;
    // (the open dialog's defaults when it has nothing to ask: this tab when
    // empty, a new one while this one searches)
    QString tas = QStringLiteral("new");
    const QString suggested = plan.value(QStringLiteral("defaultTas")).toString();
    if (answer.startsWith(QLatin1String("suggestedTas")) && !suggested.isEmpty()) {
        for (const QVariant &entry : plan.value(QStringLiteral("tases")).toList()) {
            const QVariantMap map = entry.toMap();
            if (map.value(QStringLiteral("id")).toString() == suggested &&
                map.value(QStringLiteral("sameStart"), true).toBool()) {
                tas = suggested;
            }
        }
    }
    const bool newTab = !plan.value(QStringLiteral("activeTabEmpty")).toBool() &&
            (answer.endsWith(QLatin1String("newTab")) || plan.value(QStringLiteral("activeTabSearching")).toBool());
    openPrepared(plan, tas, newTab);
    return true;
}

void TabManager::rememberOpenChoice(const QVariantMap &plan, const QString &tasChoice, bool newTab) {
    const bool suggested = tasChoice != QLatin1String("new") &&
            tasChoice == plan.value(QStringLiteral("defaultTas")).toString();
    if (tasChoice != QLatin1String("new") && !suggested) return;
    AppPreferences::Instance().setAnswer(
            QStringLiteral("openRun"), QString::fromLatin1(suggested ? "suggestedTas" : "newTas") +
                                               QString::fromLatin1(newTab ? "-newTab" : "-thisTab"));
}

int TabManager::openPreparedIn(int tabIndex, const QVariantMap &plan, const QString &tasChoice) {
    TabSession *const tab = tabAt(tabIndex);
    if (tab == nullptr) return -1;
    // a searching tab keeps its TAS: refused before a new TAS is made for it
    if (tab->controller()->running()) {
        emit refused(QStringLiteral("This tab is searching: stop it first, or open the TAS in a new tab."));
        return -1;
    }
    return openPlan(plan, tasChoice, false, tab);
}

int TabManager::openPlan(const QVariantMap &plan, const QString &tasChoice, bool newTab, TabSession *into,
                         bool reuseEmptyTab) {
    const QString path = plan.value(QStringLiteral("path")).toString();
    const QString mapKey = plan.value(QStringLiteral("mapKey")).toString();
    const bool hasInputs = plan.value(QStringLiteral("hasInputs")).toBool();
    const QString inputs = plan.value(QStringLiteral("inputs")).toString();
    TabSession *const active = into;
    if (current() != nullptr) emit leavingCurrent();
    // an empty tab takes what is opened
    if (reuseEmptyTab && active != nullptr && (active->tas() == nullptr || !active->tas()->stored()))
        newTab = false;
    // a replay's, or a run code's (plan kind "code", its own source)
    const QString kind = plan.value(QStringLiteral("kind"), QStringLiteral("replay")).toString();
    const QVariantMap source = plan.contains(QStringLiteral("source"))
            ? plan.value(QStringLiteral("source")).toMap() : QVariantMap{{QStringLiteral("replay"), path}};
    Tas *tas = nullptr;
    if (tasChoice == QLatin1String("new") || tasChoice.isEmpty()) {
        TasLibrary::NewTas values;
        values.mapKey = mapKey;
        values.mapName = plan.value(QStringLiteral("mapName")).toString();
        values.scenarioPath = path;
        values.name = plan.value(QStringLiteral("name")).toString();
        values.baseScript = inputs;
        values.kind = hasInputs ? kind : QStringLiteral("start");
        values.source = hasInputs ? source : QVariantMap{};
        if (plan.contains(QStringLiteral("validationSeed")))
            values.validationSeed = static_cast<std::uint32_t>(plan.value(QStringLiteral("validationSeed")).toLongLong());
        values.defaultSetup = active != nullptr ? active->setup()->values() : QVariantMap{};
        if (active != nullptr) {
            values.tabId = active->id();
            values.tabName = active->name();
        }
        tas = library_.create(values);
    } else {
        tas = library_.load(mapKey, tasChoice);
        if (tas == nullptr) {
            emit refused(QStringLiteral("That TAS is gone."));
            return -1;
        }
        if (hasInputs) {
            std::optional<std::uint32_t> seed;
            if (plan.contains(QStringLiteral("validationSeed")))
                seed = static_cast<std::uint32_t>(plan.value(QStringLiteral("validationSeed")).toLongLong());
            const auto *const codes = static_cast<const ShareCodes *>(shareCodes_);
            if (codes->effectiveSeed(path, seed) != codes->effectiveSeed(tas->scenarioPath(), tas->validationSeed())) {
                emit refused(QStringLiteral("%1 starts from another validation seed: these inputs would not run the "
                                            "same in it. Open them as a new TAS.").arg(tas->name()));
                return -1;
            }
            const bool searching = std::any_of(tabs_.begin(), tabs_.end(), [tas](const TabSession *session) {
                return session->tas() == tas && session->controller()->running();
            });
            diagnostics::Log("TAS %s: base replaced by %s%s", qUtf8Printable(tas->name()), qUtf8Printable(path),
                             searching ? " (its searches take it at their next restart)" : "");
            tas->setBase(inputs, {kind, active != nullptr ? active->id() : QString(),
                                  active != nullptr ? active->name() : QString(), source, {}});
        }
    }
    viewer::ReadMapAgainIfFilesWereMissing(tas->scenarioPath());
    return showTas(tas, newTab, active);
}

void TabManager::planRun(const RunToOpen &run,
                         std::function<void(const QVariantMap &, const QString &)> ready) {
    const QString packs = AppPreferences::Instance().packsDirectory();
    // (the read holds nothing of this object, and closing waits for it as for
    // every background task: the answer never comes to a TabManager gone)
    auto *const watcher = new QFutureWatcher<OpenedFile>(this);
    connect(watcher, &QFutureWatcher<OpenedFile>::finished, this, [this, watcher, run, ready = std::move(ready)] {
        const OpenedFile opened = watcher->result();
        watcher->deleteLater();
        if (!opened.error.isEmpty()) {
            ready({}, opened.error);
            return;
        }
        const QVariantList tases = tasChoices(opened.mapKey, run.scenarioPath, run.validationSeed, true);
        QVariantMap plan{{QStringLiteral("path"), run.scenarioPath},
                         {QStringLiteral("mapKey"), opened.mapKey},
                         {QStringLiteral("mapName"), opened.mapName},
                         {QStringLiteral("name"), run.name.isEmpty() ? opened.mapName : run.name},
                         {QStringLiteral("hasInputs"), true},
                         {QStringLiteral("inputs"), run.inputScript},
                         {QStringLiteral("tases"), tases}};
        if (run.validationSeed) {
            plan.insert(QStringLiteral("validationSeed"), static_cast<qint64>(*run.validationSeed));
        }
        ready(plan, {});
    });
    watcher->setFuture(QtConcurrent::run([packs, path = run.scenarioPath] { return ReadFile(packs, path); }));
}

QVariantList TabManager::tasChoices(const QString &mapKey, const QString &path, std::optional<std::uint32_t> seed,
                                    bool hasInputs) const {
    const auto *const codes = static_cast<const ShareCodes *>(shareCodes_);
    const std::optional<std::uint32_t> start = hasInputs ? codes->effectiveSeed(path, seed) : std::nullopt;
    QVariantList tases;
    for (const Tas *tas : library_.tasesForMap(mapKey)) {
        const bool same = !hasInputs || codes->effectiveSeed(tas->scenarioPath(), tas->validationSeed()) == start;
        tases.append(QVariantMap{{QStringLiteral("id"), tas->id()},
                                 {QStringLiteral("name"), tas->name()},
                                 {QStringLiteral("sameStart"), same}});
    }
    return tases;
}

QVariantList TabManager::sameMapTabs() const {
    QVariantList result;
    const TabSession *const active = current();
    if (active == nullptr || active->tas() == nullptr || active->tas()->mapKey().isEmpty()) return result;
    for (int index = 0; index < count(); ++index) {
        const TabSession *const session = tabs_[static_cast<std::size_t>(index)];
        if (session == active || session->tas() == nullptr ||
            session->tas()->mapKey() != active->tas()->mapKey())
            continue;
        result.append(QVariantMap{{QStringLiteral("tabId"), session->id()},
                                  {QStringLiteral("name"), session->name()},
                                  {QStringLiteral("index"), index}});
    }
    return result;
}

void TabManager::setRemoteSearch(remote::RemoteSearch *remote) {
    remote_ = remote;
    updateRemote();
}

// Each tab's device rows say which other tabs search on them (they share them).
void TabManager::updateSharedDevices() {
    for (TabSession *session : tabs_) {
        QVariantMap tabsByDevice;
        // and the other tabs searching on its TAS that restart: from its base
        QStringList restartingOnTas;
        for (TabSession *other : tabs_) {
            if (other == session) continue;
            for (const QString &id : other->controller()->runningDeviceIds()) {
                QStringList names = tabsByDevice.value(id).toStringList();
                names << other->name();
                tabsByDevice.insert(id, names);
            }
            if (session->tas() != nullptr && other->tas() == session->tas() && other->controller()->running() &&
                other->controller()->autoRestarts())
                restartingOnTas << other->name();
        }
        session->controller()->setDevicesInOtherTabs(tabsByDevice);
        session->controller()->setTasRestartingInOtherTabs(restartingOnTas);
    }
}

void TabManager::updateRemote() {
    updateSharedDevices();
    if (remote_ == nullptr) return;
    if (remoteOwner_ == nullptr || !remoteOwner_->controller()->running()) remoteOwner_ = current();
    bool gpuBusy = false;
    for (TabSession *session : tabs_) {
        session->controller()->setRemoteSearch(session == remoteOwner_ ? remote_.data() : nullptr);
        gpuBusy |= session->controller()->searchingOnLocalGpu();
    }
    // lent machines use this window's Packs, and wait while this computer
    // searches on its GPU
    remote_->setPacksDirectory(AppPreferences::Instance().packsDirectory());
    remote_->setLocalGpuBusy(gpuBusy);
}

// 0.3 kept one search setup in the app's settings, under the keys a tab's
// setup uses now; 0.4.0 started its first tab without it. Once: a tab whose
// passes were never set takes it (keys the tab has stay as they are).
void TabManager::importSearchSetupOf03() {
    AppSettings &settings = AppSettings::Instance();
    const QString done = QStringLiteral("tabs/searchSetupOf03Imported");
    if (settings.value(done, false).toBool()) return;
    settings.setValue(done, true);
    if (!settings.contains(QStringLiteral("composition/modifiers"))) return;
    QVariantMap old;
    for (const QString &prefix : {QStringLiteral("composition/"), QStringLiteral("selection/"),
                                  QStringLiteral("configuration/"), QStringLiteral("targets/"),
                                  QStringLiteral("physics/"), QStringLiteral("search/")}) {
        for (const QString &key : settings.keys(prefix)) old.insert(key, settings.value(key));
    }
    int imported = 0;
    for (TabSession *session : tabs_) {
        SetupStore *const setup = session->setup();
        if (setup->contains(QStringLiteral("composition/modifiers"))) continue;
        for (auto it = old.cbegin(); it != old.cend(); ++it) {
            if (!setup->contains(it.key())) setup->setValue(it.key(), it.value());
        }
        ++imported;
    }
    diagnostics::Log("tabs: 0.3's search setup taken by %d tab(s)", imported);
}

void TabManager::updateMapKeys() {
    QStringList keys, looks;
    for (const TabSession *session : tabs_) {
        const QString key = session->viewer()->loadedMapKey();
        if (!key.isEmpty() && !keys.contains(key)) keys.push_back(key);
        const QString look = session->viewer()->loadedLookKey();
        if (!look.isEmpty() && !looks.contains(look)) looks.push_back(look);
    }
    if (keys == mapKeys_ && looks == mapLookKeys_) return;
    mapKeys_ = keys;
    mapLookKeys_ = looks;
    emit mapKeysChanged();
}

void TabManager::updateGhosts() {
    TabSession *const active = current();
    if (ghostsShownIn_ != nullptr && ghostsShownIn_ != active) ghostsShownIn_->viewer()->setGhosts({});
    ghostsShownIn_ = active;
    if (active == nullptr) return;
    std::vector<viewer::RaceViewerGhost> ghosts;
    if (AppPreferences::Instance().tabGhosts() && !active->viewer()->loadedMapKey().isEmpty()) {
        for (const QVariant &entry : sameMapTabs()) {
            const TabSession *const other = tabAt(entry.toMap().value(QStringLiteral("index")).toInt());
            if (other == nullptr || other->viewer()->loadedMapKey() != active->viewer()->loadedMapKey()) continue;
            ghosts.push_back({other->id(), QStringLiteral("Tab: %1").arg(other->name()), other->viewer()->ghostFrames()});
        }
    }
    if (!extraGhosts_.empty() && active->viewer()->loadedMapKey() == extraGhostsMap_)
        ghosts.insert(ghosts.end(), extraGhosts_.begin(), extraGhosts_.end());
    active->viewer()->setGhosts(std::move(ghosts));
}

void TabManager::setExtraGhosts(const QString &mapKey, std::vector<viewer::RaceViewerGhost> ghosts) {
    if (ghosts.empty() && extraGhosts_.empty()) return;
    extraGhostsMap_ = mapKey;
    extraGhosts_ = std::move(ghosts);
    updateGhosts();
}

void TabManager::scheduleSave() {
    if (restoring_ || shuttingDown_) return;
    saveTimer_.start();
}

void TabManager::save() {
    saveTimer_.stop();
    QVariantList records;
    for (const TabSession *session : tabs_) records.append(session->record());
    const TabSession *const active = current();
    const QVariantMap saved{{QStringLiteral("activeTab"), active != nullptr ? active->id() : QString()},
                            {QStringLiteral("tabs"), records}};
    // one new tab, nothing done in it: no tab to keep beside those found
    // in the file when the results folder comes back
    const Tas *const only = tabs_.size() == 1 ? tabs_.front()->tas() : nullptr;
    const bool empty = only != nullptr && !only->stored() && only->scenarioPath().isEmpty() &&
            only->baseScript().isEmpty() && tabs_.front()->customName().isEmpty();
    FileWriter::Instance().run([self = QPointer<TabManager>(this), known = saveFailing_, file = savedTabs_,
                                path = TabsFile(), tabs = QJsonObject::fromVariantMap(saved), empty] {
        const bool ok = file->write(path, tabs, empty);
        if (!ok && !known) diagnostics::Log("tabs: cannot be saved in %s", qUtf8Printable(path));
        QMetaObject::invokeMethod(qApp, [self, ok, path] {
            if (self) self->saved(ok, path);
        }, Qt::QueuedConnection);
    });
}

void TabManager::saved(bool ok, const QString &path) {
    if (ok) {
        if (saveFailing_) diagnostics::Log("tabs: saved again");
        saveFailing_ = false;
        saveRetryTimer_.stop();
        return;
    }
    // tried again until it works; told once
    if (!shuttingDown_) saveRetryTimer_.start();
    if (std::exchange(saveFailing_, true)) return;
    emit refused(tr("Your open tabs could not be saved in %1. ForeverTAS keeps trying. Check your results folder and free space.")
                         .arg(QDir::toNativeSeparators(QFileInfo(path).absolutePath())));
}

void TabManager::flush() {
    if (saveTimer_.isActive() || !shuttingDown_) save();
    library_.flush();
    FileWriter::Instance().flush();
}

void TabManager::requestShutdown() {
    if (!shuttingDown_) save();
    shuttingDown_ = true;
    for (TabSession *session : tabs_) {
        session->controller()->requestShutdown();
        session->viewer()->requestShutdown();
    }
    for (const QPointer<TabSession> &session : closing_) {
        if (session) {
            session->controller()->requestShutdown();
            session->viewer()->requestShutdown();
        }
    }
    AppPreferences::Instance().requestShutdown();
    static_cast<ShareCodes *>(shareCodes_)->requestShutdown();
    static_cast<AttemptPreview *>(attemptPreview_)->requestShutdown();
    emit shutdownRequested();
    InterruptBackgroundThreads();
}

bool TabManager::shutdownReady() const {
    for (const TabSession *session : tabs_) {
        if (!session->controller()->shutdownReady() || !session->viewer()->shutdownReady()) return false;
    }
    for (const QPointer<TabSession> &session : closing_) {
        if (session && (!session->controller()->shutdownReady() || !session->viewer()->shutdownReady())) return false;
    }
    return AppPreferences::Instance().shutdownReady() && RunningBackgroundThreads().isEmpty();
}

QString TabManager::shutdownPending() const {
    QStringList pending;
    for (const TabSession *session : tabs_) {
        const QStringList parts = session->controller()->shutdownPending() + session->viewer()->shutdownPending();
        if (!parts.isEmpty()) pending << session->name() + QStringLiteral(": ") + parts.join(QStringLiteral(", "));
    }
    for (const QPointer<TabSession> &session : closing_) {
        if (!session) continue;
        const QStringList parts = session->controller()->shutdownPending() + session->viewer()->shutdownPending();
        if (!parts.isEmpty()) pending << session->name() + QStringLiteral(" (closed): ") + parts.join(QStringLiteral(", "));
    }
    if (!AppPreferences::Instance().shutdownReady()) pending << QStringLiteral("looking for the Packs folder");
    pending << RunningBackgroundThreads();
    return pending.join(QStringLiteral("; "));
}

}  // namespace forevertas::app
