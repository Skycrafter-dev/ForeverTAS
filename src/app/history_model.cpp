#include "app/history_model.h"

#include <QHash>

#include "app/background_threads.h"
#include "app/result_table.h"
#include "app/search_controller.h"
#include "app/search_session_store.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/algorithm_registry.h"
#include "viewer/map_identity.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSet>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <utility>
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

double DistanceRank(const HistorySearch &search) {
    return Number(search.facts.value(QStringLiteral("distanceRank")));
}

QString BackendWords(const QString &id) {
    if (id == QLatin1String("optimized-cpu")) return QStringLiteral("CPU");
    if (id == QLatin1String("multi-threaded-cpu")) return QStringLiteral("CPU threads");
    if (id == QLatin1String("cuda")) return QStringLiteral("CUDA");
    if (id == QLatin1String("hip")) return QStringLiteral("HIP");
    if (id == QLatin1String("reference")) return QStringLiteral("Reference CPU");
    return id;
}

// "Brute force · 2 passes · CPU", and "Approximate" for a search of an older version that ran so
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
        qsizetype resultIndex = 0;
        const bool distance = row.targetId == QLatin1String(kDistanceTargetEvaluationId);
        if (distance && !IsValue(Number(metrics.value(0)))) {
            // A Distance miss has no arrival time, but the result already
            // stores its distance. Do not compare metres against a time.
            for (qsizetype i = 1; i < columns.size(); ++i) {
                if (columns[i].toMap().value(QStringLiteral("kind")).toString() == QLatin1String("distance") &&
                    IsValue(Number(metrics.value(i)))) {
                    resultIndex = i;
                    break;
                }
            }
        }
        const QVariantMap resultColumn = columns[resultIndex].toMap();
        row.resultLabel = resultIndex == 0 ? resultColumn.value(QStringLiteral("label")).toString()
                                           : QStringLiteral("Distance remaining");
        row.resultKind = resultColumn.value(QStringLiteral("kind")).toString();
        row.better = resultColumn.value(QStringLiteral("better")).toString();
        row.result = Number(metrics.value(resultIndex));
        for (qsizetype i = 1; i < columns.size(); ++i) {
            if (columns.at(i).toMap().value(QStringLiteral("label")).toString() == QLatin1String("At"))
                row.raceAtMs = Number(metrics.value(i));
        }
        // the gain: from the base inputs' own result in this restart
        const QVariantList base = cycle.value(QStringLiteral("base")).toMap()
                                          .value(QStringLiteral("metrics")).toList();
        const double from = Number(base.value(resultIndex));
        // Miss distances are comparable only at the same progress level.
        const bool sameProgress = !distance || resultIndex == 0 ||
                (!IsValue(Number(base.value(0))) && Number(metrics.value(1)) == Number(base.value(1)));
        if (sameProgress && IsValue(row.result) && IsValue(from)) {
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


// Whether a result is better than another for a column whose better
// results are `better` ("lower", "higher"; a result beats none).
bool Beats(double result, double than, const QString &better) {
    if (!IsValue(result) || better.isEmpty()) return false;
    if (!IsValue(than)) return true;
    return better == QLatin1String("lower") ? result < than : result > than;
}

// A search from its session, before any restart is counted.
HistorySearch SearchOf(const QVariantMap &session) {
    HistorySearch search;
    search.session = session.value(QStringLiteral("directory")).toString();
    search.key = search.session;
    search.facts = session;
    search.tasId = session.value(QStringLiteral("tasId")).toString();
    search.tasName = session.value(QStringLiteral("tasName")).toString();
    search.tabId = session.value(QStringLiteral("tabId")).toString();
    search.tabName = session.value(QStringLiteral("tabName")).toString();
    search.targetId = session.value(QStringLiteral("targetId")).toString();
    search.target = session.value(QStringLiteral("targetLabel")).toString();
    search.settings = SettingsWords(session);
    search.passes = session.value(QStringLiteral("passes")).toStringList();
    search.created = Utc(session.value(QStringLiteral("createdUtc")).toString());
    search.last = search.created;
    return search;
}

// A restart counted in its search's figures.
void Count(HistorySearch &search, const HistoryRow &row) {
    ++search.restarts;
    if (IsValue(row.gain) && row.gain > 0.0) ++search.gains;
    if (search.resultLabel.isEmpty()) {
        search.resultLabel = row.resultLabel;
        search.resultKind = row.resultKind;
        search.better = row.better;
    }
    const bool distance = row.targetId == QLatin1String(kDistanceTargetEvaluationId);
    const double rank = distance ? Number(row.record.value(QStringLiteral("score"))) : HistoryRow::kNone;
    const bool better = IsValue(rank)
            ? IsValue(row.result) && Beats(rank, DistanceRank(search), QStringLiteral("lower"))
            : row.resultLabel == search.resultLabel && Beats(row.result, search.best, search.better);
    if (better) {
        search.resultLabel = row.resultLabel;
        search.resultKind = row.resultKind;
        search.better = row.better;
        search.best = row.result;
        if (IsValue(rank)) search.facts.insert(QStringLiteral("distanceRank"), rank);
        search.bestRestart = row.restart;
        search.bestKey = row.key;
        search.bestRunning = row.running;
    }
    // someone else's: their result as they show it (the first row's)
    if (!IsValue(search.best) && search.bestText.isEmpty() && !row.resultText.isEmpty()) {
        search.bestText = row.resultText;
        search.bestKey = row.key;
    }
    search.last = std::max(search.last, row.at);
    if (!row.running) search.lastRestart = std::max(search.lastRestart, row.restart);
}

// The search someone else's row (TAS together) belongs to.
QString OthersSearchKey(const HistoryRow &row) {
    return QStringLiteral("others:") + (row.ownerId.isEmpty() ? row.owner : row.ownerId) + QLatin1Char('\n') +
           row.tasId + QLatin1Char('\n') + QString::number(row.searchNumber);
}

}  // namespace

// ---- rows found by key ----

template<typename Row>
void KeyedListModel::show(std::vector<Row> &rows, QStringList &rowKeys, std::vector<Row> shown,
                          const QStringList &keys) {
    QHash<QString, Row> previous;
    for (std::size_t row = 0; row < rows.size(); ++row) previous.insert(rowKeys.at(static_cast<qsizetype>(row)), rows[row]);
    // rows that went, ...
    const QSet<QString> wanted(keys.cbegin(), keys.cend());
    for (int row = static_cast<int>(rows.size()) - 1; row >= 0; --row) {
        if (wanted.contains(rowKeys.at(row))) continue;
        beginRemoveRows({}, row, row);
        rows.erase(rows.begin() + row);
        rowKeys.removeAt(row);
        endRemoveRows();
    }
    // ... rows that moved and rows that came, each told as such: a list view goes back to its top when a whole new
    // order is told, and keeps its place otherwise. That is left for a sort, which moves most rows.
    constexpr int few = 8;
    const QSet<QString> present(rowKeys.cbegin(), rowKeys.cend());
    QStringList kept;
    int groups = 0;   // of rows that came, next to each other
    for (qsizetype at = 0; at < keys.size(); ++at) {
        if (present.contains(keys.at(at))) kept.push_back(keys.at(at));
        else if (at == 0 || present.contains(keys.at(at - 1))) ++groups;
    }
    std::vector<std::pair<int, int>> moves;
    QStringList order = rowKeys;
    for (int at = 0; at < kept.size() && moves.size() <= few; ++at) {
        while (order.at(at) != kept.at(at) && moves.size() <= few) {
            // one row went down, or one came up
            const bool down = order.at(at + 1) == kept.at(at);
            const int from = down ? at : static_cast<int>(order.indexOf(kept.at(at), at));
            const int to = down ? static_cast<int>(kept.indexOf(order.at(at), at)) : at;
            order.move(from, to);
            moves.emplace_back(from, to);
        }
    }
    if (moves.size() <= few && groups <= few) {
        for (const auto &[from, to] : moves) {
            beginMoveRows({}, from, from, {}, to > from ? to + 1 : to);
            rowKeys.move(from, to);
            if (to > from) std::rotate(rows.begin() + from, rows.begin() + from + 1, rows.begin() + to + 1);
            else std::rotate(rows.begin() + to, rows.begin() + from, rows.begin() + from + 1);
            endMoveRows();
        }
        for (qsizetype at = 0; at < keys.size(); ++at) {
            if (present.contains(keys.at(at))) continue;
            qsizetype end = at + 1;
            while (end < keys.size() && !present.contains(keys.at(end))) ++end;
            beginInsertRows({}, static_cast<int>(at), static_cast<int>(end - 1));
            rows.insert(rows.begin() + at, shown.begin() + at, shown.begin() + end);
            for (; at < end; ++at) rowKeys.insert(at, keys.at(at));
            endInsertRows();
        }
    } else {
        for (qsizetype at = 0; at < keys.size(); ++at) {
            if (present.contains(keys.at(at))) continue;
            const int row = static_cast<int>(rows.size());
            beginInsertRows({}, row, row);
            rows.push_back(shown[static_cast<std::size_t>(at)]);
            rowKeys.push_back(keys.at(at));
            endInsertRows();
        }
    }
    if (rowKeys != keys) {
        emit layoutAboutToBeChanged();
        const QModelIndexList before = persistentIndexList();
        QHash<QString, int> rowOf;
        for (qsizetype at = 0; at < keys.size(); ++at) rowOf.insert(keys.at(at), static_cast<int>(at));
        QModelIndexList after;
        for (const QModelIndex &index : before) after.push_back(this->index(rowOf.value(rowKeys.at(index.row()))));
        changePersistentIndexList(before, after);
        rowKeys = keys;
        rows = shown;
        emit layoutChanged();
    }
    // ... and the rows whose contents changed (a running restart's).
    rows = shown;
    for (std::size_t row = 0; row < shown.size(); ++row) {
        const auto before = previous.constFind(keys.at(static_cast<qsizetype>(row)));
        if (before != previous.cend() && before.value() == shown[row]) continue;
        emit dataChanged(index(static_cast<int>(row)), index(static_cast<int>(row)));
    }
}

// ---- the searches ----

HistorySearchesModel::HistorySearchesModel(HistoryModel *history) : KeyedListModel(history), history_(history) {}

void HistorySearchesModel::setSortKey(const QString &value) {
    setSortOrder(value, sortAscending_);
}

void HistorySearchesModel::setSortAscending(bool value) {
    setSortOrder(sortKey_, value);
}

void HistorySearchesModel::setSortOrder(const QString &key, bool ascending) {
    if (sortKey_ == key && sortAscending_ == ascending) return;
    sortKey_ = key;
    sortAscending_ = ascending;
    emit sortChanged();
    resort();
}

void HistorySearchesModel::showSearches(std::vector<SearchPtr> searches) {
    unsorted_ = std::move(searches);
    resort();
}

void HistorySearchesModel::resort() {
    std::vector<SearchPtr> shown = unsorted_;
    std::stable_sort(shown.begin(), shown.end(),
                     [this](const SearchPtr &a, const SearchPtr &b) { return less(*a, *b); });
    QStringList keys;
    keys.reserve(static_cast<qsizetype>(shown.size()));
    for (const SearchPtr &search : shown) keys.append(search->key);
    show(rows_, keys_, std::move(shown), keys);
    sharedResult_.clear();
    if (!rows_.empty()) {
        const HistorySearch *const first = rows_.front().get();
        const bool same = std::all_of(rows_.cbegin(), rows_.cend(), [first](const SearchPtr &search) {
            return search->resultLabel == first->resultLabel && search->resultKind == first->resultKind;
        });
        if (same && !first->resultLabel.isEmpty())
            sharedResult_ = {{QStringLiteral("label"), first->resultLabel}, {QStringLiteral("kind"), first->resultKind}};
    }
    emit searchesChanged();
}

bool HistorySearchesModel::less(const HistorySearch &a, const HistorySearch &b) const {
    // running searches first, then by the key chosen
    if (a.running != b.running) return a.running;
    int order = 0;
    const QString &key = sortKey_;
    if (key == QLatin1String("best")) {
        // by result column (results of different targets do not compare),
        // then best first (ascending: worst first), searches with none last
        order = CompareText(a.resultLabel, b.resultLabel);
        if (order != 0) return order < 0;
        if (IsValue(a.best) != IsValue(b.best)) return IsValue(a.best);
        if (IsValue(a.best)) {
            order = Compare(a.best, b.best) * (a.better == QLatin1String("higher") ? -1 : 1);
            if (sortAscending_) order = -order;
            if (order != 0) return order < 0;
        }
        return a.created > b.created;
    }
    if (key == QLatin1String("search")) {
        order = Compare(history_->searchNumber(a), history_->searchNumber(b));
    } else if (key == QLatin1String("restarts")) {
        order = Compare(a.restarts, b.restarts);
    } else if (key == QLatin1String("gains")) {
        order = Compare(a.gains, b.gains);
    } else if (key == QLatin1String("target")) {
        order = CompareText(a.target, b.target);
    } else if (key == QLatin1String("tas")) {
        order = CompareText(history_->tasName(a), history_->tasName(b));
    } else if (key == QLatin1String("owner")) {
        order = CompareText(a.owner, b.owner);
    }
    if (order == 0) order = Compare(static_cast<double>(a.created), static_cast<double>(b.created));
    return sortAscending_ ? order < 0 : order > 0;
}

int HistorySearchesModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : count();
}

QVariant HistorySearchesModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= count()) return {};
    return value(*rows_[static_cast<std::size_t>(index.row())], role);
}

QVariant HistorySearchesModel::value(const HistorySearch &search, int role) const {
    const auto number = [](double value) { return IsValue(value) ? QVariant(value) : QVariant(); };
    switch (role) {
    case KeyRole: return search.key;
    case OwnerRole: return search.owner;
    case LocalRole: return search.local;
    case SessionRole: return search.session;
    case TasIdRole: return search.tasId;
    case TasNameRole: return history_->tasName(search);
    case TasKnownRole: return history_->tasKnown(search);
    case TasColorRole: return history_->tasColor(search.tasId);
    case TabIdRole: return search.tabId;
    case TabNameRole: return history_->tabName(search);
    case TabOpenRole: return history_->tabOpen(search);
    case SearchNumberRole: return history_->searchNumber(search);
    case TargetIdRole: return search.targetId;
    case TargetRole: return search.target;
    case SettingsRole: return search.settings;
    case PassesRole: return search.passes;
    case CreatedRole: return search.created;
    case LastRole: return search.last;
    case RunningRole: return search.running;
    case RestartsRole: return search.restarts;
    case GainsRole: return search.gains;
    case ResultLabelRole: return search.resultLabel;
    case ResultKindRole: return search.resultKind;
    case BetterRole: return search.better;
    case BestRole: return number(search.best);
    case BestTextRole: return search.bestText;
    case BestRestartRole: return search.bestRestart;
    case BestCellRole:
    case BestCellUnitRole:
        return HistoryFormat::result({{QStringLiteral("result"), number(search.best)},
                                      {QStringLiteral("resultText"), search.bestText},
                                      {QStringLiteral("resultKind"), search.resultKind}},
                                     role == BestCellUnitRole);
    case TasBestRole: return history_->tasBest(search);
    default: return {};
    }
}

QHash<int, QByteArray> HistorySearchesModel::roleNames() const {
    return {{KeyRole, "key"}, {OwnerRole, "owner"}, {LocalRole, "local"}, {SessionRole, "session"},
            {TasIdRole, "tasId"}, {TasNameRole, "tasName"}, {TasKnownRole, "tasKnown"}, {TasColorRole, "tasColor"},
            {TabIdRole, "tabId"}, {TabNameRole, "tabName"}, {TabOpenRole, "tabOpen"},
            {SearchNumberRole, "searchNumber"}, {TargetIdRole, "targetId"}, {TargetRole, "target"},
            {SettingsRole, "settings"}, {PassesRole, "passes"}, {CreatedRole, "created"}, {LastRole, "last"},
            {RunningRole, "running"}, {RestartsRole, "restarts"}, {GainsRole, "gains"},
            {ResultLabelRole, "resultLabel"}, {ResultKindRole, "resultKind"}, {BetterRole, "better"},
            {BestRole, "best"}, {BestTextRole, "bestText"}, {BestRestartRole, "bestRestart"},
            {BestCellRole, "bestCell"}, {BestCellUnitRole, "bestCellUnit"}, {TasBestRole, "tasBest"}};
}

QVariantMap HistorySearchesModel::mapOf(const HistorySearch &search) const {
    QVariantMap values;
    const QHash<int, QByteArray> names = roleNames();
    for (auto role = names.cbegin(); role != names.cend(); ++role)
        values.insert(QString::fromLatin1(role.value()), value(search, role.key()));
    return values;
}

QVariantMap HistorySearchesModel::get(int row) const {
    return row >= 0 && row < count() ? mapOf(*rows_[static_cast<std::size_t>(row)]) : QVariantMap{};
}

int HistorySearchesModel::indexOfKey(const QString &key) const {
    const qsizetype found = keys_.indexOf(key);
    return found < 0 ? -1 : static_cast<int>(found);
}

// ---- History ----

HistoryModel::HistoryModel(TabManager *tabs, TasLibrary *library, QObject *parent)
    : KeyedListModel(parent), tabs_(tabs), library_(library) {
    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(kRefreshMs);
    connect(&refreshTimer_, &QTimer::timeout, this, &HistoryModel::refresh);
    liveTimer_.setSingleShot(true);
    liveTimer_.setInterval(kLiveMs);
    connect(&liveTimer_, &QTimer::timeout, this, [this] {
        refreshLive();
        refresh();
    });
    // (from the event loop: a panel is "shown" for a moment as the window is
    // made, and the window would wait for nothing)
    listTimer_.setSingleShot(true);
    listTimer_.setInterval(0);
    connect(&listTimer_, &QTimer::timeout, this, [this] {
        if (wanted() && listedKey_ != mapKey_ && !loading_) listSearches();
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

bool HistoryModel::wanted() const {
    return (historyShown_ || tasesShown_) && !mapKey_.isEmpty();
}

void HistoryModel::setMapKey(const QString &mapKey) {
    if (mapKey_ == mapKey) return;
    mapKey_ = mapKey;
    // what was read is of the other map
    ++listing_;
    ++rowsReading_;
    listedKey_.clear();
    changedWhileListing_.clear();
    saved_.clear();
    rows_.clear();
    live_.clear();
    savedWhileReading_.clear();
    truncated_ = false;
    readingRows_ = false;
    if (loading_) {
        loading_ = false;
        emit loadingChanged();
    }
    if (!search_.isEmpty()) {
        search_.clear();
        emit searchChanged();
    }
    legacyKeyKnown_ = !viewer::LegacyMapKey(mapKey_).isEmpty();
    emit mapKeyChanged();
    if (wanted() && !listTimer_.isActive()) listTimer_.start();
    refresh();
}

void HistoryModel::setHistoryShown(bool value) {
    if (historyShown_ == value) return;
    historyShown_ = value;
    emit shownChanged();
    if (!listTimer_.isActive()) listTimer_.start();
}

void HistoryModel::setTasesShown(bool value) {
    if (tasesShown_ == value) return;
    tasesShown_ = value;
    emit shownChanged();
    if (!listTimer_.isActive()) listTimer_.start();
}

void HistoryModel::setTasFilter(const QString &value) {
    if (tasFilter_ == value) return;
    tasFilter_ = value;
    emit filterChanged();
    refresh();
}

void HistoryModel::setSearch(const QString &key) {
    if (search_ == key) return;
    search_ = key;
    rows_.clear();
    live_.clear();
    savedWhileReading_.clear();
    truncated_ = false;
    if (allRestarts_) {
        allRestarts_ = false;
        emit allRestartsChanged();
    }
    emit searchChanged();
    readRows();
    refreshLive();
    refresh();
}

QVariantMap HistoryModel::openedSearch() const {
    const HistorySearch *const search = search_.isEmpty() ? nullptr : findSearch(search_);
    return search != nullptr ? searches_.mapOf(*search) : QVariantMap{};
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
    setSortOrder(value, sortAscending_);
}

void HistoryModel::setSortAscending(bool value) {
    setSortOrder(sortKey_, value);
}

void HistoryModel::setSortOrder(const QString &key, bool ascending) {
    if (sortKey_ == key && sortAscending_ == ascending) return;
    sortKey_ = key;
    sortAscending_ = ascending;
    emit sortChanged();
    refresh();
}

void HistoryModel::setAllRestarts(bool value) {
    if (allRestarts_ == value) return;
    allRestarts_ = value;
    emit allRestartsChanged();
    readRows();
    refresh();
}

bool HistoryModel::prepareLocalListing() {
    if (mapKey_.isEmpty() || loading_) return false;
    if (listedKey_ != mapKey_) {
        listSearches();
        return false;
    }
    return !readingRows_;
}

void HistoryModel::reload() {
    legacyKeyKnown_ = !viewer::LegacyMapKey(mapKey_).isEmpty();
    listedKey_.clear();
    if (!wanted()) return;
    ++listing_;   // (a reading under way is of the History before)
    loading_ = false;
    listSearches();
    readRows();
    refresh();
}

void HistoryModel::openFolder(const QString &searchKey) const {
    const HistorySearch *const search = findSearch(searchKey);
    if (search != nullptr && search->local && QFileInfo(search->session).isDir())
        QDesktopServices::openUrl(QUrl::fromLocalFile(search->session));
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

std::optional<HistorySearch> HistoryModel::ReadSearch(const QString &directory) {
    SearchSessionStore::RecoverInterrupted(directory);
    const std::vector<std::uint64_t> numbers = SearchSessionStore::RestartNumbers(directory);
    if (numbers.empty()) return std::nullopt;
    const QVariantMap session = SearchSessionStore::Session(directory);
    HistorySearch search = SearchOf(session);
    // what History counted last time (restarts up to upTo), then the restarts saved since
    const QVariantMap summary = SearchSessionStore::Summary(directory);
    const bool distance = search.targetId == QLatin1String(kDistanceTargetEvaluationId);
    // Older cached summaries only counted arrival times. Re-read just these
    // sessions once so their existing misses can become the visible result.
    if (!summary.isEmpty() && (!distance || summary.value(QStringLiteral("distanceDisplayV1")).toBool())) {
        search.restarts = summary.value(QStringLiteral("restarts")).toInt();
        search.lastRestart = summary.value(QStringLiteral("upTo"), -1).toLongLong();
        search.gains = summary.value(QStringLiteral("gains")).toInt();
        search.resultLabel = summary.value(QStringLiteral("resultLabel")).toString();
        search.resultKind = summary.value(QStringLiteral("resultKind")).toString();
        search.better = summary.value(QStringLiteral("better")).toString();
        search.best = Number(summary.value(QStringLiteral("best")));
        if (summary.contains(QStringLiteral("distanceRank")))
            search.facts.insert(QStringLiteral("distanceRank"), summary.value(QStringLiteral("distanceRank")));
        search.bestRestart = summary.value(QStringLiteral("bestRestart"), -1).toLongLong();
        if (search.bestRestart >= 0)
            search.bestKey = search.session + QLatin1Char('#') + QString::number(search.bestRestart);
        search.last = std::max(search.created, summary.value(QStringLiteral("last")).toLongLong());
    }
    const qint64 counted = search.lastRestart;
    for (const std::uint64_t number : numbers) {
        if (static_cast<qint64>(number) <= counted) continue;
        const QVariantMap cycle = SearchSessionStore::Cycle(directory, number);
        if (!cycle.isEmpty()) Count(search, RowOf(session, cycle));
        search.lastRestart = std::max(search.lastRestart, static_cast<qint64>(number));
    }
    if (search.lastRestart != counted) {
        QVariantMap saved{{QStringLiteral("upTo"), search.lastRestart},
                          {QStringLiteral("restarts"), search.restarts},
                          {QStringLiteral("gains"), search.gains},
                          {QStringLiteral("resultLabel"), search.resultLabel},
                          {QStringLiteral("resultKind"), search.resultKind},
                          {QStringLiteral("better"), search.better},
                          {QStringLiteral("bestRestart"), search.bestRestart},
                          {QStringLiteral("last"), search.last}};
        if (IsValue(search.best)) saved.insert(QStringLiteral("best"), search.best);
        if (distance) {
            saved.insert(QStringLiteral("distanceDisplayV1"), true);
            if (IsValue(DistanceRank(search))) saved.insert(QStringLiteral("distanceRank"), DistanceRank(search));
        }
        SearchSessionStore::SaveSummary(directory, saved);
    }
    return search;
}

std::vector<HistorySearch> HistoryModel::ReadSearches(const QString &mapKey) {
    std::vector<HistorySearch> searches;
    // History saved by 0.3 is filed under its key for the map
    const QString legacyKey = viewer::LegacyMapKey(mapKey);
    for (const QString &directory : SearchSessionStore::SessionDirectories(mapKey)) {
        if (QThread::currentThread()->isInterruptionRequested()) break;   // (the app closes)
        std::optional<HistorySearch> search = ReadSearch(directory);
        if (!search) continue;
        const QString key = search->facts.value(QStringLiteral("mapKey")).toString();
        if (key != mapKey && (legacyKey.isEmpty() || key != legacyKey)) continue;
        searches.push_back(std::move(*search));
    }
    return searches;
}

// The map's searches, off the window's thread (a long History is thousands of files).
void HistoryModel::listSearches() {
    const int listing = ++listing_;
    changedWhileListing_.clear();
    const QString mapKey = mapKey_;
    legacyKeyKnown_ = !viewer::LegacyMapKey(mapKey).isEmpty();
    if (!loading_) {
        loading_ = true;
        emit loadingChanged();
    }
    QPointer<HistoryModel> self(this);
    QThread *const thread = NewBackgroundThread("reading History", [self, listing, mapKey] {
        QElapsedTimer took;
        took.start();
        auto searches = std::make_shared<std::vector<HistorySearch>>(ReadSearches(mapKey));
        diagnostics::Log("history: %d searches of the map read in %lld ms", static_cast<int>(searches->size()),
                         static_cast<long long>(took.elapsed()));
        QMetaObject::invokeMethod(qApp, [self, listing, mapKey, searches] {
            if (self == nullptr || listing != self->listing_) return;
            self->saved_.clear();
            for (HistorySearch &search : *searches)
                self->saved_.push_back(std::make_shared<const HistorySearch>(std::move(search)));
            self->listedKey_ = mapKey;
            self->refreshLive();
            self->refresh();
            self->finishListing(listing);
        }, Qt::QueuedConnection);
    });
    thread->start();
}

// A new search can finish after the directory enumeration but before its
// queued reply reaches this thread. Reconcile only the notified directories;
// a burst of restart saves costs one read per directory, not another full listing.
void HistoryModel::finishListing(int listing) {
    if (listing != listing_) return;
    if (changedWhileListing_.isEmpty()) {
        loading_ = false;
        emit loadingChanged();
        return;
    }
    const auto directories = std::exchange(changedWhileListing_, {});
    const auto map = mapKey_;
    QPointer<HistoryModel> self(this);
    auto *worker = NewBackgroundThread("reading History", [self, listing, directories, map] {
        std::vector<SearchPtr> changed;
        const auto legacy = viewer::LegacyMapKey(map);
        for (const auto &directory : directories) {
            auto record = ReadSearch(directory);
            if (!record) {
                const auto session = SearchSessionStore::Session(directory);
                if (session.isEmpty()) continue;
                record = SearchOf(session);
            }
            const auto key = record->facts.value(QStringLiteral("mapKey")).toString();
            if (key == map || (!legacy.isEmpty() && key == legacy))
                changed.push_back(std::make_shared<const HistorySearch>(std::move(*record)));
        }
        QMetaObject::invokeMethod(qApp,[self,listing,changed=std::move(changed)]{
            if (!self || listing!=self->listing_) return;
            for (const auto &entry : changed) {
                auto it=std::find_if(self->saved_.begin(),self->saved_.end(),
                                    [&](const SearchPtr &s){return s->session==entry->session;});
                if (it==self->saved_.end()) self->saved_.push_back(entry);
                else if ((*it)->lastRestart <= entry->lastRestart) *it=entry;
            }
            self->refreshLive(); self->refresh();
            self->finishListing(listing);
        },Qt::QueuedConnection);
    });
    worker->start();
}

// The restarts of the search opened, off the window's thread too.
void HistoryModel::readRows() {
    // (the rows read before stay until these come: the same search's; another's were cleared)
    const int reading = ++rowsReading_;
    savedWhileReading_.clear();
    pageOverflowWhileReading_ = false;
    const HistorySearch *const search = search_.isEmpty() ? nullptr : findSearch(search_);
    readingRows_ = search != nullptr && search->local;
    if (!readingRows_) return;
    const QVariantMap session = search->facts;
    const bool all = allRestarts_;
    QPointer<HistoryModel> self(this);
    QThread *const thread = NewBackgroundThread("reading a search's History", [self, reading, session, all] {
        bool truncated = false;
        auto rows = std::make_shared<std::vector<HistoryRow>>(ReadSession(session, all, &truncated));
        QMetaObject::invokeMethod(qApp, [self, reading, rows, truncated] {
            if (self == nullptr || reading != self->rowsReading_) return;
            self->rows_.clear();
            for (HistoryRow &row : *rows) self->rows_.push_back(std::make_shared<const HistoryRow>(std::move(row)));
            bool older = truncated || self->pageOverflowWhileReading_;
            for (const RowPtr &row : self->savedWhileReading_)
                if (self->keepSavedRow(self->rows_, row)) older = true;
            self->savedWhileReading_.clear();
            self->truncated_ = older;
            self->readingRows_ = false;
            self->refreshLive();
            self->refresh();
        }, Qt::QueuedConnection);
    });
    thread->start();
}

const HistorySearch *HistoryModel::findSearch(const QString &key) const {
    for (const SearchPtr &search : searchList_)
        if (search->key == key) return search.get();
    for (const SearchPtr &search : saved_)
        if (search->key == key) return search.get();
    return nullptr;
}

void HistoryModel::addSession(const QString &directory) {
    if (loading_) changedWhileListing_.insert(directory);
    if (listedKey_ != mapKey_) return;   // (read with the others when History is)
    for (const SearchPtr &search : saved_)
        if (search->session == directory) return;
    saved_.push_back(std::make_shared<const HistorySearch>(SearchOf(SearchSessionStore::Session(directory))));
    scheduleRefresh();
}

// Keep a disk-backed chronological page, independently of the visible sort/filter.
// Returns true if an older row is still on disk but no longer in this page.
bool HistoryModel::keepSavedRow(std::vector<RowPtr> &page, RowPtr row) const {
    auto existing = std::find_if(page.begin(),page.end(),[&](const RowPtr &v){return v->key==row->key;});
    if (existing != page.end()) { *existing=std::move(row); return false; }
    if (allRestarts_ || page.size() < SearchSessionStore::kCyclePageSize) {
        page.push_back(std::move(row));
        return false;
    }
    auto oldest = std::min_element(page.begin(),page.end(),[](const RowPtr &a,const RowPtr &b){
        return a->restart < b->restart;
    });
    if (row->restart > (*oldest)->restart) *oldest=std::move(row);
    return true;
}

void HistoryModel::addSavedRow(const QString &directory, qint64 restart) {
    if (loading_) changedWhileListing_.insert(directory);
    if (listedKey_ != mapKey_) return;
    auto found = std::find_if(saved_.begin(), saved_.end(),
                              [&directory](const SearchPtr &search) { return search->session == directory; });
    if (found == saved_.end())
        found = saved_.insert(saved_.end(), std::make_shared<const HistorySearch>(
                                                    SearchOf(SearchSessionStore::Session(directory))));
    const QVariantMap cycle = SearchSessionStore::Cycle(directory, static_cast<std::uint64_t>(restart));
    if (cycle.isEmpty()) return;
    auto row = std::make_shared<const HistoryRow>(RowOf((*found)->facts, cycle));
    if ((*found)->lastRestart < restart) {
        HistorySearch search = **found;
        Count(search, *row);
        *found = std::make_shared<const HistorySearch>(std::move(search));
    }
    if (directory == search_) {
        if (readingRows_ && keepSavedRow(savedWhileReading_, row)) pageOverflowWhileReading_ = true;
        if (keepSavedRow(rows_, std::move(row))) truncated_ = true;
    }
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
    running_.clear();
    if (tabs_ == nullptr || mapKey_.isEmpty() || listedKey_ != mapKey_) return;
    for (int index = 0; index < tabs_->count(); ++index) {
        const TabSession *const tab = tabs_->tabAt(index);
        const SearchController *const controller = tab->controller();
        const Tas *const tas = tab->tas();
        if (tas == nullptr || tas->mapKey() != mapKey_ || !controller->running()) continue;
        const QString directory = controller->searchSessionDirectory();
        if (directory.isEmpty()) continue;
        const HistorySearch *search = nullptr;
        for (const SearchPtr &known : saved_)
            if (known->session == directory) search = known.get();
        if (search == nullptr) {
            saved_.push_back(std::make_shared<const HistorySearch>(SearchOf(SearchSessionStore::Session(directory))));
            search = saved_.back().get();
        }
        const QVariantMap live = controller->liveRow();
        // (a restart that has found nothing yet: running all the same, its
        // number the one after the last saved)
        const bool found = !live.value(QStringLiteral("columns")).toList().isEmpty();
        const qint64 restart = found ? live.value(QStringLiteral("restart")).toLongLong() : search->lastRestart + 1;
        if (restart <= search->lastRestart) {
            running_.insert(directory, nullptr);   // (saved: it is among the rows)
            continue;
        }
        HistoryRow row = RowOf(search->facts, found ? live : QVariantMap{{QStringLiteral("restart"), restart}});
        row.running = true;
        auto pointer = std::make_shared<const HistoryRow>(std::move(row));
        running_.insert(directory, pointer);
        if (directory == search_ &&
            std::none_of(rows_.cbegin(), rows_.cend(), [&pointer](const RowPtr &row) { return row->key == pointer->key; }))
            live_.push_back(pointer);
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
    if (search_.isEmpty()) return all;
    all.reserve(rows_.size() + live_.size());
    all.insert(all.end(), rows_.begin(), rows_.end());
    all.insert(all.end(), live_.begin(), live_.end());
    for (const Source &source : sources_) {
        if (!source.mapKey.isEmpty() && source.mapKey != mapKey_) continue;
        for (const RowPtr &row : source.rows)
            if (OthersSearchKey(*row) == search_) all.push_back(row);
    }
    return all;
}

std::vector<HistoryModel::SearchPtr> HistoryModel::allSearches() const {
    std::vector<SearchPtr> all;
    all.reserve(saved_.size());
    // ours, with the restart running in each that runs
    for (const SearchPtr &search : saved_) {
        const auto running = running_.constFind(search->session);
        if (running == running_.cend()) {
            all.push_back(search);
            continue;
        }
        HistorySearch shown = *search;
        shown.running = true;
        if (running.value() != nullptr) Count(shown, *running.value());
        all.push_back(std::make_shared<const HistorySearch>(std::move(shown)));
    }
    // someone else's (TAS together), by their search
    QHash<QString, HistorySearch> others;
    QStringList order;
    for (const Source &source : sources_) {
        if (!source.mapKey.isEmpty() && source.mapKey != mapKey_) continue;
        for (const RowPtr &row : source.rows) {
            const QString key = OthersSearchKey(*row);
            auto found = others.find(key);
            if (found == others.end()) {
                HistorySearch search;
                search.key = key;
                search.local = false;
                search.owner = row->owner;
                search.ownerId = row->ownerId;
                search.tasId = row->tasId;
                search.tasName = row->tasName;
                search.tabName = row->tabName;
                search.searchNumber = row->searchNumber;
                search.target = row->target;
                search.settings = row->settings;
                search.passes = row->passes;
                search.created = row->at;
                search.last = row->at;
                found = others.insert(key, search);
                order.append(key);
            }
            found->created = row->at > 0 && (found->created == 0 || row->at < found->created) ? row->at : found->created;
            found->running = found->running || row->running;
            Count(*found, *row);
        }
    }
    for (const QString &key : std::as_const(order)) all.push_back(std::make_shared<const HistorySearch>(others.value(key)));
    return all;
}

// What every search and row reads from elsewhere: kept, search numbers,
// the TASes' bests, TAS colours.
void HistoryModel::derive() {
    kept_.clear();
    searchNumbers_.clear();
    best_.clear();
    bestRows_.clear();
    tasColors_.clear();
    // kept: a TAS's lineage entry from a session's restart
    if (library_ != nullptr && !mapKey_.isEmpty()) {
        const QList<Tas *> tases = library_->tasesForMap(mapKey_);
        QHash<QString, KeptOfTas> read;
        for (int index = 0; index < tases.size(); ++index) {
            const Tas *const tas = tases.at(index);
            tasColors_.insert(tas->id(), index);
            const auto known = keptOfTas_.constFind(tas->id());
            const bool current = known != keptOfTas_.cend() && known->serial == tas->editSerial();
            KeptOfTas kept = current ? *known : KeptOfTas{tas->editSerial(), {}};
            const QVariantList lineage = current ? QVariantList() : tas->lineage();
            for (const QVariant &entry : lineage) {
                const QVariantMap change = entry.toMap();
                const QVariantMap source = change.value(QStringLiteral("source")).toMap();
                const QString session = source.value(QStringLiteral("session")).toString();
                if (session.isEmpty() || !source.contains(QStringLiteral("restart"))) continue;
                kept.rows.append({session + QLatin1Char('#') +
                                          QString::number(source.value(QStringLiteral("restart")).toLongLong()),
                                  QVariantMap{{QStringLiteral("tasId"), tas->id()},
                                              {QStringLiteral("tasName"), tas->name()},
                                              {QStringLiteral("revision"), change.value(QStringLiteral("revision"))},
                                              {QStringLiteral("kind"), change.value(QStringLiteral("kind"))},
                                              {QStringLiteral("utc"), change.value(QStringLiteral("utc"))}}});
            }
            for (const auto &row : std::as_const(kept.rows)) kept_[row.first].append(row.second);
            // (a lineage that could not be read is asked for again)
            if (current || !lineage.isEmpty() || tas->lineageCount() == 0) read.insert(tas->id(), std::move(kept));
        }
        keptOfTas_ = std::move(read);
    }
    // a search's number among its TAS's searches, oldest first
    std::vector<const HistorySearch *> ours;
    for (const SearchPtr &search : searchList_)
        if (search->local) ours.push_back(search.get());
    std::stable_sort(ours.begin(), ours.end(),
                     [](const HistorySearch *a, const HistorySearch *b) { return a->created < b->created; });
    QHash<QString, int> perTas;
    for (const HistorySearch *search : ours) searchNumbers_.insert(search->session, ++perTas[search->tasId]);
    int nextColor = static_cast<int>(tasColors_.size());
    // the best search of each TAS for each target
    QHash<QString, const HistorySearch *> best;
    for (const SearchPtr &search : searchList_) {
        if (!tasColors_.contains(search->tasId)) tasColors_.insert(search->tasId, nextColor++);
        if (!IsValue(search->best) || search->better.isEmpty()) continue;
        const bool distance = search->local && search->targetId == QLatin1String(kDistanceTargetEvaluationId);
        const QString group = search->owner + QLatin1Char('\n') + search->tasId + QLatin1Char('\n') +
                (distance ? search->targetId : search->resultLabel);
        const HistorySearch *&current = best[group];
        if (current == nullptr || (distance && IsValue(DistanceRank(*search))
                ? Beats(DistanceRank(*search), DistanceRank(*current), QStringLiteral("lower"))
                : Beats(search->best, current->best, search->better))) current = search.get();
    }
    for (const HistorySearch *search : std::as_const(best)) {
        best_.insert(search->key);
        bestRows_.insert(search->bestKey);
    }
}

bool HistoryModel::accepts(const HistoryRow &row) const {
    return !improvedOnly_ || (IsValue(row.gain) && row.gain > 0.0);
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
    searchList_ = allSearches();
    derive();
    // the searches shown: the TAS's, with every word of the filter
    std::vector<SearchPtr> shownSearches;
    int tasCount = 0;
    int theirs = 0;
    QSet<QString> tases;
    const QStringList words = textFilter_.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const SearchPtr &search : searchList_) {
        if (!search->local) ++theirs;
        if (!tasFilter_.isEmpty() && search->tasId != tasFilter_) continue;
        ++tasCount;
        const QString haystack = QStringList{tasName(*search), tabName(*search), search->target, search->settings,
                                             search->owner, search->resultLabel, search->passes.join(QLatin1Char(' '))}
                                         .join(QLatin1Char(' '));
        if (std::any_of(words.cbegin(), words.cend(),
                        [&haystack](const QString &word) { return !haystack.contains(word, Qt::CaseInsensitive); }))
            continue;
        shownSearches.push_back(search);
        tases.insert(search->owner + QLatin1Char('\n') + search->tasId);
    }
    searches_.showSearches(std::move(shownSearches));
    // the restarts of the search opened
    std::vector<RowPtr> all = allRows();
    std::vector<RowPtr> shown;
    for (const RowPtr &row : all)
        if (accepts(*row)) shown.push_back(row);
    std::stable_sort(shown.begin(), shown.end(),
                     [this](const RowPtr &a, const RowPtr &b) { return less(*a, *b); });
    QStringList keys;
    keys.reserve(static_cast<qsizetype>(shown.size()));
    for (const RowPtr &row : shown) keys.append(row->key);
    show(visible_, visibleKeys_, std::move(shown), keys);
    sharedResult_.clear();
    if (!visible_.empty()) {
        const HistoryRow *const first = visible_.front().get();
        const bool same = std::all_of(visible_.cbegin(), visible_.cend(), [first](const RowPtr &row) {
            return row->resultLabel == first->resultLabel && row->resultKind == first->resultKind;
        });
        if (same && !first->resultLabel.isEmpty())
            sharedResult_ = {{QStringLiteral("label"), first->resultLabel}, {QStringLiteral("kind"), first->resultKind}};
    }
    allCount_ = static_cast<int>(all.size());
    searchCount_ = static_cast<int>(searchList_.size());
    tasSearchCount_ = tasCount;
    othersCount_ = theirs;
    ownerShown_ = theirs > 0;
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
    case BestRole: return bestRows_.contains(row.key);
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
    const int number = searchNumbers_.value(entry->session, 0);
    setup.insert(QStringLiteral("name"),
                 number > 0 ? tr("%1, search %2, restart %3").arg(entry->tasName).arg(number).arg(entry->restart)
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
    const HistorySearch *latest = nullptr;
    for (const SearchPtr &search : searchList_) {
        if (search->tasId != tasId || !search->local || !IsValue(search->best)) continue;
        if (latest == nullptr || (search->running && !latest->running) ||
            (search->running == latest->running && search->last > latest->last))
            latest = search.get();
    }
    if (latest == nullptr) return {};
    const HistorySearch *best = nullptr;
    const bool distance = latest->targetId == QLatin1String(kDistanceTargetEvaluationId);
    for (const SearchPtr &search : searchList_) {
        if (search->tasId != tasId || !search->local || !IsValue(search->best) ||
            (distance ? search->targetId != latest->targetId : search->resultLabel != latest->resultLabel)) continue;
        if (best == nullptr || (distance && IsValue(DistanceRank(*search))
                ? Beats(DistanceRank(*search), DistanceRank(*best), QStringLiteral("lower"))
                : Beats(search->best, best->best, latest->better))) best = search.get();
    }
    return {{QStringLiteral("key"), best->bestKey},
            {QStringLiteral("result"), best->best},
            {QStringLiteral("resultKind"), best->resultKind},
            {QStringLiteral("resultLabel"), best->resultLabel},
            {QStringLiteral("target"), best->target},
            {QStringLiteral("restart"), best->bestRestart},
            {QStringLiteral("session"), best->session},
            {QStringLiteral("searchNumber"), searchNumbers_.value(best->session, 0)},
            {QStringLiteral("running"), best->bestRunning}};
}

int HistoryModel::rowsOfTas(const QString &tasId) const {
    int rows = 0;
    for (const SearchPtr &search : searchList_) rows += search->tasId == tasId ? search->restarts : 0;
    return rows;
}

QVariantMap HistoryModel::searchOf(const QString &session) const {
    for (const SearchPtr &search : searchList_) {
        if (search->session != session || session.isEmpty()) continue;
        return {{QStringLiteral("searchNumber"), searchNumbers_.value(session, 0)},
                {QStringLiteral("tasName"), search->tasName},
                {QStringLiteral("tabName"), search->tabName},
                {QStringLiteral("target"), search->target}};
    }
    return {};
}

int HistoryModel::searchNumber(const HistorySearch &search) const {
    return search.local ? searchNumbers_.value(search.session, 0) : search.searchNumber;
}

int HistoryModel::tasColor(const QString &tasId) const {
    return tasColors_.value(tasId, 0);
}

QString HistoryModel::tasName(const HistorySearch &search) const {
    const Tas *const tas = search.local && library_ != nullptr ? library_->find(search.tasId) : nullptr;
    return tas != nullptr ? tas->name() : search.tasName;
}

bool HistoryModel::tasKnown(const HistorySearch &search) const {
    return !search.local || (library_ != nullptr && library_->find(search.tasId) != nullptr);
}

QString HistoryModel::tabName(const HistorySearch &search) const {
    if (search.local && tabs_ != nullptr && !search.tabId.isEmpty()) {
        const int at = tabs_->indexOf(search.tabId);
        if (at >= 0) return tabs_->tabAt(at)->name();
    }
    return search.tabName;
}

bool HistoryModel::tabOpen(const HistorySearch &search) const {
    return search.local && tabs_ != nullptr && !search.tabId.isEmpty() && tabs_->indexOf(search.tabId) >= 0;
}

bool HistoryModel::tasBest(const HistorySearch &search) const {
    return best_.contains(search.key);
}

}  // namespace forevertas::app
