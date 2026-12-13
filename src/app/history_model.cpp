#include "app/history_model.h"

#include <QHash>

#include "app/result_table.h"
#include "app/search_controller.h"
#include "app/search_session_store.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "viewer/map_identity.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace forevertas::app {
namespace {

constexpr int kRefreshMs = 0;
// running restarts change many times a second: shown at most this often
constexpr int kLiveMs = 500;

bool IsValue(double value) {
    return std::isfinite(value);
}

double Number(const QVariant &value) {
    if (!value.isValid() || value.isNull()) return HistoryRow::kNone;
    bool ok = false;
    const double number = value.toDouble(&ok);
    return ok ? number : HistoryRow::kNone;
}

qint64 Utc(const QString &iso) {
    const QDateTime when = QDateTime::fromString(iso, Qt::ISODateWithMs);
    return when.isValid() ? when.toMSecsSinceEpoch() : 0;
}

QString BackendWords(const QString &id) {
    if (id == QLatin1String("optimized-cpu")) return QStringLiteral("CPU");
    if (id == QLatin1String("multi-threaded-cpu")) return QStringLiteral("CPU threads");
    if (id == QLatin1String("cuda")) return QStringLiteral("CUDA");
    if (id == QLatin1String("hip")) return QStringLiteral("HIP");
    if (id == QLatin1String("reference")) return QStringLiteral("Reference CPU");
    return id;
}

// "Brute force · 2 passes · CPU · Approximate"
QString SettingsWords(const QVariantMap &session) {
    QStringList parts;
    const QString search = session.value(QStringLiteral("searchName")).toString();
    if (!search.isEmpty()) parts.append(search);
    const int passes = static_cast<int>(session.value(QStringLiteral("passes")).toList().size());
    if (session.contains(QStringLiteral("passes")))
        parts.append(passes == 1 ? QStringLiteral("1 pass") : QStringLiteral("%1 passes").arg(passes));
    const QString backend = BackendWords(session.value(QStringLiteral("backend")).toString());
    if (!backend.isEmpty()) parts.append(backend);
    if (session.value(QStringLiteral("approximate")).toBool()) parts.append(QStringLiteral("Approximate"));
    return parts.join(QStringLiteral(" · "));
}

// A saved or running restart (SearchSessionStore row) of a session.
HistoryRow RowOf(const QVariantMap &session, const QVariantMap &cycle) {
    HistoryRow row;
    row.session = session.value(QStringLiteral("directory")).toString();
    row.restart = cycle.value(QStringLiteral("restart")).toLongLong();
    row.key = row.session + QLatin1Char('#') + QString::number(row.restart);
    row.tasId = session.value(QStringLiteral("tasId")).toString();
    row.tasName = session.value(QStringLiteral("tasName")).toString();
    row.tabId = session.value(QStringLiteral("tabId")).toString();
    row.tabName = session.value(QStringLiteral("tabName")).toString();
    row.running = cycle.value(QStringLiteral("running")).toBool();
    row.aborted = cycle.value(QStringLiteral("aborted")).toBool();
    row.baseRevision = cycle.contains(QStringLiteral("baseRevision"))
            ? cycle.value(QStringLiteral("baseRevision")).toInt() : -1;
    row.targetId = session.value(QStringLiteral("targetId")).toString();
    row.target = session.value(QStringLiteral("targetLabel")).toString();
    row.settings = SettingsWords(session);
    row.passes = session.value(QStringLiteral("passes")).toStringList();
    row.changesFromMs = session.value(QStringLiteral("changesFromMs"), -1).toLongLong();
    row.packsDirectory = session.value(QStringLiteral("packsDirectory")).toString();
    row.replayPath = session.value(QStringLiteral("replayPath")).toString();
    row.inputFile = cycle.value(QStringLiteral("inputFile")).toString();
    const QVariantList columns = cycle.value(QStringLiteral("columns")).toList();
    const QVariantList metrics = cycle.value(QStringLiteral("metrics")).toList();
    if (!columns.isEmpty()) {
        const QVariantMap first = columns.first().toMap();
        row.resultLabel = first.value(QStringLiteral("label")).toString();
        row.resultKind = first.value(QStringLiteral("kind")).toString();
        row.better = first.value(QStringLiteral("better")).toString();
        row.result = Number(metrics.value(0));
        for (qsizetype i = 1; i < columns.size(); ++i) {
            if (columns.at(i).toMap().value(QStringLiteral("label")).toString() == QLatin1String("At"))
                row.raceAtMs = Number(metrics.value(i));
        }
        // the gain: from the base inputs' own result in this restart
        const QVariantList base = cycle.value(QStringLiteral("base")).toMap()
                                          .value(QStringLiteral("metrics")).toList();
        const double from = Number(base.value(0));
        if (IsValue(row.result) && IsValue(from)) {
            row.change = row.result - from;
            if (row.better == QLatin1String("lower")) row.gain = -row.change;
            else if (row.better == QLatin1String("higher")) row.gain = row.change;
        }
    }
    row.attempts = Number(cycle.value(QStringLiteral("attemptsExact"), cycle.value(QStringLiteral("attempts"))));
    row.attemptsText = cycle.value(QStringLiteral("attemptsText")).toString();
    row.attemptsExactText = cycle.value(QStringLiteral("attemptsExactText")).toString();
    row.elapsedMs = cycle.value(QStringLiteral("elapsedMs"), -1).toLongLong();
    row.at = Utc(cycle.value(QStringLiteral("savedUtc")).toString());
    if (row.at == 0) row.at = row.running ? QDateTime::currentMSecsSinceEpoch()
                                          : Utc(session.value(QStringLiteral("createdUtc")).toString());
    row.record = cycle;
    return row;
}

int Compare(double a, double b) {
    const bool aMissing = !IsValue(a), bMissing = !IsValue(b);
    if (aMissing != bMissing) return aMissing ? 1 : -1;   // missing last, either way
    if (aMissing || a == b) return 0;
    return a < b ? -1 : 1;
}

int CompareText(const QString &a, const QString &b) {
    if (a.isEmpty() != b.isEmpty()) return a.isEmpty() ? 1 : -1;
    return a.compare(b, Qt::CaseInsensitive);
}

}  // namespace

HistoryModel::HistoryModel(TabManager *tabs, TasLibrary *library, QObject *parent)
    : QAbstractListModel(parent), tabs_(tabs), library_(library) {
    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(kRefreshMs);
    connect(&refreshTimer_, &QTimer::timeout, this, &HistoryModel::refresh);
    liveTimer_.setSingleShot(true);
    liveTimer_.setInterval(kLiveMs);
    connect(&liveTimer_, &QTimer::timeout, this, [this] {
        refreshLive();
        refresh();
    });
    if (library_ != nullptr) {
        connect(library_, &TasLibrary::tasChanged, this, [this](Tas *tas) {
            if (tas->mapKey() == mapKey_) scheduleRefresh();
        });
        connect(library_, &TasLibrary::tasAdded, this, [this](Tas *tas) {
            if (tas->mapKey() == mapKey_) scheduleRefresh();
        });
        connect(library_, &TasLibrary::tasRemoved, this, [this](const QString &, const QString &mapKey) {
            if (mapKey == mapKey_) scheduleRefresh();
        });
    }
    if (tabs_ != nullptr) {
        connect(tabs_, &TabManager::countChanged, this, &HistoryModel::watchTabs);
        connect(tabs_, &TabManager::historySessionCreated, this,
                [this](const QString &mapKey, const QString &directory) {
                    if (mapKey == mapKey_) addSession(directory);
                });
        connect(tabs_, &TabManager::historyRowSaved, this,
                [this](const QString &mapKey, const QString &directory, qint64 restart) {
                    if (mapKey == mapKey_) addSavedRow(directory, restart);
                });
        watchTabs();
    }
}

HistoryModel::~HistoryModel() {
    for (Source &source : sources_)
        for (const auto &connection : source.connections) disconnect(connection);
    for (const auto &connection : tabConnections_) disconnect(connection);
}

void HistoryModel::setMapKey(const QString &mapKey) {
    if (mapKey_ == mapKey) return;
    mapKey_ = mapKey;
    sessionFilter_.clear();
    loadSaved();
    refreshLive();
    emit mapKeyChanged();
    refresh();
}

void HistoryModel::setTasFilter(const QString &value) {
    if (tasFilter_ == value) return;
    tasFilter_ = value;
    emit filterChanged();
    refresh();
}

void HistoryModel::setSessionFilter(const QString &value) {
    if (sessionFilter_ == value) return;
    sessionFilter_ = value;
    emit filterChanged();
    refresh();
}

void HistoryModel::setTextFilter(const QString &value) {
    if (textFilter_ == value) return;
    textFilter_ = value;
    emit filterChanged();
    refresh();
}

void HistoryModel::setImprovedOnly(bool value) {
    if (improvedOnly_ == value) return;
    improvedOnly_ = value;
    emit filterChanged();
    refresh();
}

void HistoryModel::setSortKey(const QString &value) {
    if (sortKey_ == value) return;
    sortKey_ = value;
    emit sortChanged();
    refresh();
}

void HistoryModel::setSortAscending(bool value) {
    if (sortAscending_ == value) return;
    sortAscending_ = value;
    emit sortChanged();
    refresh();
}

void HistoryModel::setAllRestarts(bool value) {
    if (allRestarts_ == value) return;
    allRestarts_ = value;
    emit allRestartsChanged();
    reload();
}

void HistoryModel::reload() {
    loadSaved();
    refreshLive();
    refresh();
}

std::vector<HistoryRow> HistoryModel::ReadSession(const QVariantMap &session, bool allRestarts, bool *truncated) {
    std::vector<HistoryRow> rows;
    const QString directory = session.value(QStringLiteral("directory")).toString();
    SearchSessionStore::CyclePage page = SearchSessionStore::ReadCyclePage(directory);
    QVariantList cycles = page.rows;
    while (allRestarts && page.hasOlder && !page.rows.isEmpty()) {
        const auto anchor = page.rows.first().toMap().value(QStringLiteral("restart")).toULongLong();
        page = SearchSessionStore::ReadCyclePage(directory, anchor, true);
        cycles = page.rows + cycles;
    }
    if (truncated != nullptr && page.hasOlder) *truncated = true;
    rows.reserve(static_cast<std::size_t>(cycles.size()));
    for (const QVariant &cycle : std::as_const(cycles)) rows.push_back(RowOf(session, cycle.toMap()));
    return rows;
}

void HistoryModel::loadSaved() {
    rows_.clear();
    truncated_ = false;
    sessions_.clear();
    legacyKeyKnown_ = false;
    if (mapKey_.isEmpty()) return;
    legacyKeyKnown_ = !viewer::LegacyMapKey(mapKey_).isEmpty();
    sessions_ = SearchSessionStore::SessionsForMap(mapKey_);
    for (const QVariant &session : std::as_const(sessions_)) {
        for (HistoryRow &row : ReadSession(session.toMap(), allRestarts_, &truncated_))
            rows_.push_back(std::make_shared<const HistoryRow>(std::move(row)));
    }
}

void HistoryModel::addSession(const QString &directory) {
    for (const QVariant &session : std::as_const(sessions_))
        if (session.toMap().value(QStringLiteral("directory")).toString() == directory) return;
    sessions_.append(SearchSessionStore::Session(directory));
    scheduleRefresh();
}

void HistoryModel::addSavedRow(const QString &directory, qint64 restart) {
    QVariantMap session;
    for (const QVariant &known : std::as_const(sessions_)) {
        if (known.toMap().value(QStringLiteral("directory")).toString() == directory) session = known.toMap();
    }
    if (session.isEmpty()) {
        session = SearchSessionStore::Session(directory);
        sessions_.append(session);
    }
    const QVariantMap cycle = SearchSessionStore::Cycle(directory, static_cast<std::uint64_t>(restart));
    if (cycle.isEmpty()) return;
    auto row = std::make_shared<const HistoryRow>(RowOf(session, cycle));
    const auto existing = std::find_if(rows_.begin(), rows_.end(),
                                       [&row](const RowPtr &other) { return other->key == row->key; });
    if (existing != rows_.end()) *existing = std::move(row);
    else rows_.push_back(std::move(row));
    refreshLive();
    scheduleRefresh();
}

void HistoryModel::watchTabs() {
    for (const auto &connection : tabConnections_) disconnect(connection);
    tabConnections_.clear();
    if (tabs_ == nullptr) return;
    for (int index = 0; index < tabs_->count(); ++index) {
        TabSession *const session = tabs_->tabAt(index);
        SearchController *const controller = session->controller();
        tabConnections_.push_back(connect(controller, &SearchController::liveRowChanged, this, [this] {
            if (!liveTimer_.isActive()) liveTimer_.start();
        }));
        tabConnections_.push_back(connect(controller, &SearchController::runningChanged, this, [this] {
            refreshLive();
            scheduleRefresh();
        }));
        tabConnections_.push_back(connect(session, &TabSession::nameChanged, this, &HistoryModel::scheduleRefresh));
        tabConnections_.push_back(connect(session, &TabSession::tasChanged, this, &HistoryModel::scheduleRefresh));
    }
    refreshLive();
    scheduleRefresh();
}

// The restarts running in the tabs on this map, until they are saved.
void HistoryModel::refreshLive() {
    live_.clear();
    if (tabs_ == nullptr || mapKey_.isEmpty()) return;
    for (int index = 0; index < tabs_->count(); ++index) {
        const TabSession *const tab = tabs_->tabAt(index);
        const SearchController *const controller = tab->controller();
        const Tas *const tas = tab->tas();
        if (tas == nullptr || tas->mapKey() != mapKey_ || !controller->running()) continue;
        const QVariantMap live = controller->liveRow();
        const QString directory = controller->searchSessionDirectory();
        if (live.value(QStringLiteral("columns")).toList().isEmpty() || directory.isEmpty()) continue;
        const qint64 restart = live.value(QStringLiteral("restart")).toLongLong();
        const QString key = directory + QLatin1Char('#') + QString::number(restart);
        if (std::any_of(rows_.cbegin(), rows_.cend(), [&key](const RowPtr &row) { return row->key == key; }))
            continue;
        QVariantMap session;
        for (const QVariant &known : std::as_const(sessions_)) {
            if (known.toMap().value(QStringLiteral("directory")).toString() == directory) session = known.toMap();
        }
        if (session.isEmpty()) session = SearchSessionStore::Session(directory);
        HistoryRow row = RowOf(session, live);
        row.running = true;
        live_.push_back(std::make_shared<const HistoryRow>(std::move(row)));
    }
}

void HistoryModel::addSource(QAbstractItemModel *source, const QVariantMap &roles, const QString &mapKey) {
    if (source == nullptr) return;
    removeSource(source);
    Source entry;
    entry.model = source;
    entry.roles = roles;
    entry.mapKey = mapKey;
    const auto changed = [this, source] {
        for (Source &known : sources_) {
            if (known.model == source) readSource(known);
        }
        scheduleRefresh();
    };
    entry.connections = {
            connect(source, &QAbstractItemModel::rowsInserted, this, changed),
            connect(source, &QAbstractItemModel::rowsRemoved, this, changed),
            connect(source, &QAbstractItemModel::rowsMoved, this, changed),
            connect(source, &QAbstractItemModel::dataChanged, this, changed),
            connect(source, &QAbstractItemModel::modelReset, this, changed),
            connect(source, &QAbstractItemModel::layoutChanged, this, changed),
            connect(source, &QObject::destroyed, this, [this, source] { removeSource(source); })};
    sources_.push_back(std::move(entry));
    readSource(sources_.back());
    scheduleRefresh();
}

void HistoryModel::removeSource(QAbstractItemModel *source) {
    const auto found = std::find_if(sources_.begin(), sources_.end(), [source](const Source &known) {
        return known.model == source || known.model.isNull();
    });
    if (found == sources_.end()) return;
    for (const auto &connection : found->connections) disconnect(connection);
    sources_.erase(found);
    scheduleRefresh();
}

void HistoryModel::readSource(Source &source) {
    source.rows.clear();
    QAbstractItemModel *const model = source.model;
    if (model == nullptr) return;
    // their role ids by our role names
    QHash<QString, int> ids;
    const QHash<int, QByteArray> theirs = model->roleNames();
    const QHash<int, QByteArray> ours = roleNames();
    for (auto role = ours.cbegin(); role != ours.cend(); ++role) {
        const QString name = QString::fromLatin1(role.value());
        const QString theirName = source.roles.value(name, name).toString();
        for (auto their = theirs.cbegin(); their != theirs.cend(); ++their) {
            if (QString::fromLatin1(their.value()) == theirName) ids.insert(name, their.key());
        }
    }
    const int sourceIndex = static_cast<int>(&source - sources_.data());
    for (int index = 0; index < model->rowCount(); ++index) {
        const QModelIndex at = model->index(index, 0);
        const auto get = [&](const char *name) {
            const auto id = ids.constFind(QString::fromLatin1(name));
            return id == ids.cend() ? QVariant() : model->data(at, id.value());
        };
        HistoryRow row;
        row.local = false;
        row.owner = get("owner").toString();
        if (row.owner.isEmpty()) row.owner = QStringLiteral("Someone");
        row.ownerId = get("ownerId").toString();
        row.rowId = get("rowId").toString();
        const QString key = get("key").toString();
        row.key = QStringLiteral("source%1:").arg(sourceIndex) + (key.isEmpty() ? QString::number(index) : key);
        row.tasId = get("tasId").toString();
        row.tasName = get("tasName").toString();
        if (row.tasId.isEmpty()) row.tasId = row.owner + QLatin1Char('/') + row.tasName;
        row.tabName = get("tabName").toString();
        row.searchNumber = get("searchNumber").toInt();
        row.restart = get("restart").isValid() ? get("restart").toLongLong() : -1;
        row.running = get("running").toBool();
        row.baseRevision = get("baseRevision").isValid() ? get("baseRevision").toInt() : -1;
        row.target = get("target").toString();
        row.settings = get("settings").toString();
        row.resultLabel = get("resultLabel").toString();
        row.resultKind = get("resultKind").toString();
        row.better = get("better").toString();
        row.result = Number(get("result"));
        row.resultText = get("resultText").toString();
        row.change = Number(get("change"));
        row.changeText = get("changeText").toString();
        row.gain = Number(get("gain"));
        if (!IsValue(row.gain) && IsValue(row.change)) {
            if (row.better == QLatin1String("lower")) row.gain = -row.change;
            else if (row.better == QLatin1String("higher")) row.gain = row.change;
        }
        row.attempts = Number(get("attempts"));
        row.attemptsText = get("attemptsText").toString();
        row.elapsedMs = get("elapsedMs").isValid() ? get("elapsedMs").toLongLong() : -1;
        row.at = get("at").toLongLong();
        row.source = get("source").toString();
        source.rows.push_back(std::make_shared<const HistoryRow>(std::move(row)));
    }
}

std::vector<HistoryModel::RowPtr> HistoryModel::allRows() const {
    std::vector<RowPtr> all;
    all.reserve(rows_.size() + live_.size());
    all.insert(all.end(), rows_.begin(), rows_.end());
    all.insert(all.end(), live_.begin(), live_.end());
    for (const Source &source : sources_) {
        if (!source.mapKey.isEmpty() && source.mapKey != mapKey_) continue;
        all.insert(all.end(), source.rows.begin(), source.rows.end());
    }
    return all;
}

// What every row's roles read from elsewhere: kept, search numbers, best,
// TAS colours.
void HistoryModel::derive() {
    kept_.clear();
    searchNumbers_.clear();
    best_.clear();
    tasColors_.clear();
    // kept: a TAS's lineage entry from a session's restart
    if (library_ != nullptr && !mapKey_.isEmpty()) {
        const QList<Tas *> tases = library_->tasesForMap(mapKey_);
        for (int index = 0; index < tases.size(); ++index) {
            const Tas *const tas = tases.at(index);
            tasColors_.insert(tas->id(), index);
            for (const QVariant &entry : tas->lineage()) {
                const QVariantMap change = entry.toMap();
                const QVariantMap source = change.value(QStringLiteral("source")).toMap();
                const QString session = source.value(QStringLiteral("session")).toString();
                if (session.isEmpty() || !source.contains(QStringLiteral("restart"))) continue;
                kept_[session + QLatin1Char('#') + QString::number(source.value(QStringLiteral("restart")).toLongLong())]
                        .append(QVariantMap{{QStringLiteral("tasId"), tas->id()},
                                            {QStringLiteral("tasName"), tas->name()},
                                            {QStringLiteral("revision"), change.value(QStringLiteral("revision"))},
                                            {QStringLiteral("kind"), change.value(QStringLiteral("kind"))},
                                            {QStringLiteral("utc"), change.value(QStringLiteral("utc"))}});
            }
        }
    }
    // a search's number among its TAS's searches, oldest first
    std::vector<std::pair<qint64, QVariantMap>> sessions;
    for (const QVariant &session : std::as_const(sessions_)) {
        const QVariantMap map = session.toMap();
        sessions.emplace_back(Utc(map.value(QStringLiteral("createdUtc")).toString()), map);
    }
    std::stable_sort(sessions.begin(), sessions.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    QHash<QString, int> perTas;
    for (const auto &[created, session] : sessions) {
        const int number = ++perTas[session.value(QStringLiteral("tasId")).toString()];
        searchNumbers_.insert(session.value(QStringLiteral("directory")).toString(), number);
    }
    int nextColor = static_cast<int>(tasColors_.size());
    // the best of each TAS for each target
    QHash<QString, const HistoryRow *> best;
    const std::vector<RowPtr> all = allRows();
    for (const RowPtr &row : all) {
        if (!tasColors_.contains(row->tasId)) tasColors_.insert(row->tasId, nextColor++);
        if (!IsValue(row->result) || row->better.isEmpty()) continue;
        const QString group = row->owner + QLatin1Char('\n') + row->tasId + QLatin1Char('\n') + row->resultLabel;
        const HistoryRow *&current = best[group];
        const bool better = current == nullptr ||
                (row->better == QLatin1String("lower") ? row->result < current->result
                                                       : row->result > current->result);
        if (better) current = row.get();
    }
    for (const HistoryRow *row : std::as_const(best)) best_.insert(row->key);
}

bool HistoryModel::accepts(const HistoryRow &row) const {
    if (!tasFilter_.isEmpty() && row.tasId != tasFilter_) return false;
    if (!sessionFilter_.isEmpty() && row.session != sessionFilter_) return false;
    if (improvedOnly_ && !(IsValue(row.gain) && row.gain > 0.0)) return false;
    if (!textFilter_.trimmed().isEmpty()) {
        const QString tasName = value(row, TasNameRole).toString();
        const QString tabName = value(row, TabNameRole).toString();
        const QString haystack = QStringList{tasName, tabName, row.target, row.settings, row.owner,
                                             row.resultLabel, row.passes.join(QLatin1Char(' ')), row.source}
                                         .join(QLatin1Char(' '));
        for (const QString &word : textFilter_.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            if (!haystack.contains(word, Qt::CaseInsensitive)) return false;
        }
    }
    return true;
}

bool HistoryModel::less(const HistoryRow &a, const HistoryRow &b) const {
    // running restarts first, then by the key chosen
    if (a.running != b.running) return a.running;
    int order = 0;
    const QString &key = sortKey_;
    if (key == QLatin1String("result")) {
        // by result column (results of different targets do not compare),
        // then best first (ascending: worst first), rows with none last
        order = CompareText(a.resultLabel, b.resultLabel);
        if (order != 0) return order < 0;
        if (IsValue(a.result) != IsValue(b.result)) return IsValue(a.result);
        if (IsValue(a.result)) {
            order = Compare(a.result, b.result) * (a.better == QLatin1String("higher") ? -1 : 1);
            if (sortAscending_) order = -order;
            if (order != 0) return order < 0;
        }
        return a.at > b.at;
    }
    if (key == QLatin1String("gain") || key == QLatin1String("attempts")) {
        const double av = key == QLatin1String("gain") ? a.gain : a.attempts;
        const double bv = key == QLatin1String("gain") ? b.gain : b.attempts;
        order = Compare(av, bv);
        if (order != 0 && (!IsValue(av) || !IsValue(bv))) return order < 0;
    } else if (key == QLatin1String("raceAt")) {
        order = Compare(a.raceAtMs, b.raceAtMs);
        if (order != 0 && (!IsValue(a.raceAtMs) || !IsValue(b.raceAtMs))) return order < 0;
    } else if (key == QLatin1String("elapsed")) {
        order = Compare(a.elapsedMs < 0 ? HistoryRow::kNone : static_cast<double>(a.elapsedMs),
                        b.elapsedMs < 0 ? HistoryRow::kNone : static_cast<double>(b.elapsedMs));
    } else if (key == QLatin1String("tas")) {
        order = CompareText(value(a, TasNameRole).toString(), value(b, TasNameRole).toString());
    } else if (key == QLatin1String("tab")) {
        order = CompareText(value(a, TabNameRole).toString(), value(b, TabNameRole).toString());
    } else if (key == QLatin1String("owner")) {
        order = CompareText(a.owner, b.owner);
    } else if (key == QLatin1String("target")) {
        order = CompareText(a.target, b.target);
    } else if (key == QLatin1String("search")) {
        order = Compare(value(a, SearchNumberRole).toDouble(), value(b, SearchNumberRole).toDouble());
        if (order == 0) order = Compare(static_cast<double>(a.restart), static_cast<double>(b.restart));
    } else if (key == QLatin1String("restart")) {
        order = Compare(static_cast<double>(a.restart), static_cast<double>(b.restart));
    } else if (key == QLatin1String("base")) {
        order = Compare(static_cast<double>(a.baseRevision), static_cast<double>(b.baseRevision));
    }
    if (order == 0) order = Compare(static_cast<double>(a.at), static_cast<double>(b.at));
    if (order == 0) order = Compare(static_cast<double>(a.restart), static_cast<double>(b.restart));
    return sortAscending_ ? order < 0 : order > 0;
}

void HistoryModel::scheduleRefresh() {
    if (!refreshTimer_.isActive()) refreshTimer_.start();
}

void HistoryModel::refresh() {
    refreshTimer_.stop();
    derive();
    std::vector<RowPtr> all = allRows();
    // owners: shown as soon as a row is someone else's (even when all the rows are: none would look like yours)
    int theirs = 0;
    for (const RowPtr &row : all)
        if (!row->local) ++theirs;
    const bool ownerShown = theirs > 0;
    std::vector<RowPtr> shown;
    int tasCount = 0;
    QSet<QString> tases;
    for (const RowPtr &row : all) {
        if (tasFilter_.isEmpty() || row->tasId == tasFilter_) ++tasCount;
        if (!accepts(*row)) continue;
        shown.push_back(row);
        tases.insert(row->owner + QLatin1Char('\n') + row->tasId);
    }
    std::stable_sort(shown.begin(), shown.end(),
                     [this](const RowPtr &a, const RowPtr &b) { return less(*a, *b); });
    QStringList keys;
    keys.reserve(static_cast<qsizetype>(shown.size()));
    for (const RowPtr &row : shown) keys.append(row->key);
    // Only what changed (a reset would put the list back at its top, and
    // repaint every row, on every live update of a search):
    QHash<QString, RowPtr> previous;
    for (std::size_t row = 0; row < visible_.size(); ++row) previous.insert(visibleKeys_.at(static_cast<qsizetype>(row)), visible_[row]);
    // rows that went, ...
    const QSet<QString> wanted(keys.cbegin(), keys.cend());
    for (int row = static_cast<int>(visible_.size()) - 1; row >= 0; --row) {
        if (wanted.contains(visibleKeys_.at(row))) continue;
        beginRemoveRows({}, row, row);
        visible_.erase(visible_.begin() + row);
        visibleKeys_.removeAt(row);
        endRemoveRows();
    }
    // ... rows that came (at the end for now), ...
    const QSet<QString> present(visibleKeys_.cbegin(), visibleKeys_.cend());
    for (qsizetype at = 0; at < keys.size(); ++at) {
        if (present.contains(keys.at(at))) continue;
        const int row = static_cast<int>(visible_.size());
        beginInsertRows({}, row, row);
        visible_.push_back(shown[static_cast<std::size_t>(at)]);
        visibleKeys_.push_back(keys.at(at));
        endInsertRows();
    }
    // ... the new order (views keep their place), ...
    if (visibleKeys_ != keys) {
        emit layoutAboutToBeChanged();
        const QModelIndexList before = persistentIndexList();
        QHash<QString, int> rowOf;
        for (qsizetype at = 0; at < keys.size(); ++at) rowOf.insert(keys.at(at), static_cast<int>(at));
        QModelIndexList after;
        for (const QModelIndex &index : before) after.push_back(this->index(rowOf.value(visibleKeys_.at(index.row()))));
        changePersistentIndexList(before, after);
        visibleKeys_ = keys;
        visible_ = shown;
        emit layoutChanged();
    }
    // ... and the rows whose contents changed (a running restart's).
    visible_ = shown;
    for (std::size_t row = 0; row < shown.size(); ++row) {
        const auto before = previous.constFind(keys.at(static_cast<qsizetype>(row)));
        if (before != previous.cend() && before.value() == shown[row]) continue;
        emit dataChanged(index(static_cast<int>(row)), index(static_cast<int>(row)));
    }
    sharedResult_.clear();
    if (!visible_.empty()) {
        const HistoryRow *const first = visible_.front().get();
        const bool same = std::all_of(visible_.cbegin(), visible_.cend(), [first](const RowPtr &row) {
            return row->resultLabel == first->resultLabel && row->resultKind == first->resultKind;
        });
        if (same && !first->resultLabel.isEmpty())
            sharedResult_ = {{QStringLiteral("label"), first->resultLabel}, {QStringLiteral("kind"), first->resultKind}};
    }
    tasCount_ = tasCount;
    allCount_ = static_cast<int>(all.size());
    othersCount_ = theirs;
    ownerShown_ = ownerShown;
    severalTases_ = tases.size() > 1;
    emit rowsChanged();
}

const HistoryRow *HistoryModel::visibleRow(int row) const {
    return row >= 0 && row < static_cast<int>(visible_.size()) ? visible_[static_cast<std::size_t>(row)].get()
                                                                : nullptr;
}

int HistoryModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : count();
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const {
    const HistoryRow *const row = index.isValid() ? visibleRow(index.row()) : nullptr;
    return row == nullptr ? QVariant() : value(*row, role);
}

QVariant HistoryModel::value(const HistoryRow &row, int role) const {
    const auto number = [](double value) { return IsValue(value) ? QVariant(value) : QVariant(); };
    const Tas *const tas = row.local && library_ != nullptr ? library_->find(row.tasId) : nullptr;
    switch (role) {
    case KeyRole: return row.key;
    case OwnerRole: return row.owner;
    case OwnerIdRole: return row.ownerId;
    case RowIdRole: return row.rowId;
    case LocalRole: return row.local;
    case TasIdRole: return row.tasId;
    case TasNameRole: return tas != nullptr ? tas->name() : row.tasName;
    case TasKnownRole: return !row.local || tas != nullptr;
    case TasColorRole: return tasColors_.value(row.tasId, 0);
    case TasRevisionRole: return tas != nullptr ? tas->baseRevision() : -1;
    case TabIdRole: return row.tabId;
    case TabNameRole: {
        if (row.local && tabs_ != nullptr && !row.tabId.isEmpty()) {
            const int at = tabs_->indexOf(row.tabId);
            if (at >= 0) return tabs_->tabAt(at)->name();
        }
        return row.tabName;
    }
    case TabOpenRole: return row.local && tabs_ != nullptr && !row.tabId.isEmpty() && tabs_->indexOf(row.tabId) >= 0;
    case SessionRole: return row.session;
    case SearchNumberRole: return row.local ? searchNumbers_.value(row.session, 0) : row.searchNumber;
    case RestartRole: return row.restart;
    case RunningRole: return row.running;
    case AbortedRole: return row.aborted;
    case BaseRevisionRole: return row.baseRevision;
    case TargetIdRole: return row.targetId;
    case TargetRole: return row.target;
    case SettingsRole: return row.settings;
    case PassesRole: return row.passes;
    case ResultLabelRole: return row.resultLabel;
    case ResultKindRole: return row.resultKind;
    case BetterRole: return row.better;
    case ResultRole: return number(row.result);
    case ResultTextRole: return row.resultText;
    case ChangeRole: return number(row.change);
    case ChangeTextRole: return row.changeText;
    case GainRole: return number(row.gain);
    case AttemptsRole: return number(row.attempts);
    case AttemptsTextRole: return row.attemptsText;
    case AttemptsExactTextRole: return row.attemptsExactText;
    case ElapsedRole: return row.elapsedMs;
    case RaceAtRole: return IsValue(row.raceAtMs) ? QVariant(row.raceAtMs) : QVariant();
    case ChangesFromRole: return row.changesFromMs;
    case AtRole: return row.at;
    case SourceRole: return row.source;
    case KeptRole: return kept_.value(row.key);
    case BestRole: return best_.contains(row.key);
    case RecordRole: return row.record;
    case ResultCellRole:
    case ResultCellUnitRole:
    case ChangeCellRole:
    case DirectionRole: {
        const QVariantMap figures{{QStringLiteral("result"), number(row.result)},
                                  {QStringLiteral("resultText"), row.resultText},
                                  {QStringLiteral("resultKind"), row.resultKind},
                                  {QStringLiteral("change"), number(row.change)},
                                  {QStringLiteral("changeText"), row.changeText},
                                  {QStringLiteral("gain"), number(row.gain)}};
        if (role == DirectionRole) return HistoryFormat::direction(figures);
        if (role == ChangeCellRole) return HistoryFormat::change(figures, false);
        return HistoryFormat::result(figures, role == ResultCellUnitRole);
    }
    default: return {};
    }
}

QHash<int, QByteArray> HistoryModel::roleNames() const {
    return {{KeyRole, "key"}, {OwnerRole, "owner"}, {OwnerIdRole, "ownerId"},
            {RowIdRole, "rowId"}, {LocalRole, "local"}, {TasIdRole, "tasId"},
            {TasNameRole, "tasName"}, {TasKnownRole, "tasKnown"}, {TasColorRole, "tasColor"},
            {TasRevisionRole, "tasRevision"}, {TabIdRole, "tabId"}, {TabNameRole, "tabName"},
            {TabOpenRole, "tabOpen"}, {SessionRole, "session"}, {SearchNumberRole, "searchNumber"},
            {RestartRole, "restart"}, {RunningRole, "running"}, {AbortedRole, "aborted"},
            {BaseRevisionRole, "baseRevision"}, {TargetIdRole, "targetId"}, {TargetRole, "target"},
            {SettingsRole, "settings"}, {PassesRole, "passes"}, {ResultLabelRole, "resultLabel"},
            {ResultKindRole, "resultKind"}, {BetterRole, "better"}, {ResultRole, "result"},
            {ResultTextRole, "resultText"}, {ChangeRole, "change"}, {ChangeTextRole, "changeText"},
            {GainRole, "gain"}, {AttemptsRole, "attempts"}, {AttemptsTextRole, "attemptsText"},
            {AttemptsExactTextRole, "attemptsExactText"}, {ElapsedRole, "elapsedMs"}, {AtRole, "at"}, {RaceAtRole, "raceAtMs"}, {ChangesFromRole, "changesFromMs"},
            {SourceRole, "source"}, {KeptRole, "kept"}, {BestRole, "best"}, {RecordRole, "record"},
            {ResultCellRole, "resultCell"}, {ResultCellUnitRole, "resultCellUnit"}, {ChangeCellRole, "changeCell"},
            {DirectionRole, "direction"}};
}

QVariantMap HistoryModel::get(int row) const {
    QVariantMap values;
    const HistoryRow *const entry = visibleRow(row);
    if (entry == nullptr) return values;
    const QHash<int, QByteArray> names = roleNames();
    for (auto role = names.cbegin(); role != names.cend(); ++role)
        values.insert(QString::fromLatin1(role.value()), value(*entry, role.key()));
    return values;
}

int HistoryModel::indexOfKey(const QString &key) const {
    const qsizetype found = visibleKeys_.indexOf(key);
    return found < 0 ? -1 : static_cast<int>(found);
}

int HistoryModel::indexOf(const QString &session, qint64 restart) const {
    return indexOfKey(session + QLatin1Char('#') + QString::number(restart));
}

QString HistoryModel::inputsOf(int row) const {
    const HistoryRow *const entry = visibleRow(row);
    if (entry == nullptr || !entry->local || entry->session.isEmpty()) return {};
    if (entry->running) {
        const int tab = runningTab(row);
        return tab >= 0 ? tabs_->tabAt(tab)->controller()->bestInputsText() : QString();
    }
    return SearchSessionStore::Inputs(entry->session, entry->inputFile);
}

int HistoryModel::runningTab(int row) const {
    const HistoryRow *const entry = visibleRow(row);
    if (entry == nullptr || !entry->local || !entry->running || entry->session.isEmpty() || tabs_ == nullptr)
        return -1;
    for (int index = 0; index < tabs_->count(); ++index) {
        const SearchController *const controller = tabs_->tabAt(index)->controller();
        if (controller->running() && controller->searchSessionDirectory() == entry->session) return index;
    }
    return -1;
}

QVariantMap HistoryModel::setupOf(int row) const {
    const HistoryRow *const entry = visibleRow(row);
    if (entry == nullptr || !entry->local || entry->session.isEmpty()) return {};
    QVariantMap setup = SearchSessionStore::Setup(
            entry->session, entry->record.value(QStringLiteral("modifierSeeds")).toList());
    if (setup.isEmpty()) return {};
    setup.insert(QStringLiteral("name"),
                 entry->searchNumber > 0
                         ? tr("%1, search %2, restart %3").arg(entry->tasName).arg(entry->searchNumber).arg(entry->restart)
                         : tr("%1, restart %2").arg(entry->tasName).arg(entry->restart));
    return setup;
}

QString HistoryModel::baseOf(int row) const {
    const HistoryRow *const entry = visibleRow(row);
    if (entry == nullptr || !entry->local || entry->session.isEmpty() || entry->baseRevision < 0) return {};
    const QString kept = SearchSessionStore::Base(entry->session, entry->baseRevision);
    if (!kept.isEmpty() || library_ == nullptr) return kept;
    // the TAS keeps each base revision a search started from (TasLibrary::baseAt)
    return library_->baseAt(library_->find(entry->tasId), entry->baseRevision);
}

QVariantMap HistoryModel::bestOfTas(const QString &tasId) const {
    // the target it searched last
    const HistoryRow *latest = nullptr;
    const std::vector<RowPtr> all = allRows();
    for (const RowPtr &row : all) {
        if (row->tasId != tasId || !row->local || !IsValue(row->result)) continue;
        if (latest == nullptr || row->at > latest->at || (row->running && !latest->running)) latest = row.get();
    }
    if (latest == nullptr) return {};
    const HistoryRow *best = nullptr;
    for (const RowPtr &row : all) {
        if (row->tasId != tasId || !row->local || row->resultLabel != latest->resultLabel ||
            !IsValue(row->result))
            continue;
        if (best == nullptr || (latest->better == QLatin1String("lower") ? row->result < best->result
                                                                         : row->result > best->result))
            best = row.get();
    }
    return {{QStringLiteral("key"), best->key},
            {QStringLiteral("result"), best->result},
            {QStringLiteral("resultKind"), best->resultKind},
            {QStringLiteral("resultLabel"), best->resultLabel},
            {QStringLiteral("target"), best->target},
            {QStringLiteral("restart"), best->restart},
            {QStringLiteral("session"), best->session},
            {QStringLiteral("searchNumber"), searchNumbers_.value(best->session, 0)},
            {QStringLiteral("running"), best->running}};
}

int HistoryModel::rowsOfTas(const QString &tasId) const {
    int rows = 0;
    for (const RowPtr &row : allRows()) rows += row->tasId == tasId ? 1 : 0;
    return rows;
}

QVariantMap HistoryModel::searchOf(const QString &session) const {
    for (const QVariant &known : std::as_const(sessions_)) {
        const QVariantMap map = known.toMap();
        if (map.value(QStringLiteral("directory")).toString() != session) continue;
        return {{QStringLiteral("searchNumber"), searchNumbers_.value(session, 0)},
                {QStringLiteral("tasName"), map.value(QStringLiteral("tasName"))},
                {QStringLiteral("tabName"), map.value(QStringLiteral("tabName"))},
                {QStringLiteral("target"), map.value(QStringLiteral("targetLabel"))}};
    }
    return {};
}

}  // namespace forevertas::app
