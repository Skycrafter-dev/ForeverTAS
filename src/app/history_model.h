#ifndef FOREVERTAS_APP_HISTORY_MODEL_H
#define FOREVERTAS_APP_HISTORY_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace forevertas::app {

class HistoryModel;
class TabManager;
class TabSession;
class TasLibrary;

// One History row (docs/TABS.md, "The History and TASes panels"): a restart
// of a search, saved or running, of this ForeverTAS or someone else's.
struct HistoryRow {
    static constexpr double kNone = std::numeric_limits<double>::quiet_NaN();

    QString key;            // unique in the model
    QString owner;          // whose row it is: "" for this ForeverTAS
    QString ownerId;        // its source's id for the owner (TAS together: the person)
    QString rowId;          // its source's id for the row (TAS together: to ask for its inputs)
    bool local = true;      // this ForeverTAS's (its inputs can be read)
    QString tasId;
    QString tasName;
    QString tabId;
    QString tabName;
    QString session;        // the session folder ("" for others' rows)
    int searchNumber = 0;   // the search's place among its TAS's searches (1 = first)
    qint64 restart = -1;
    bool running = false;
    bool aborted = false;
    int baseRevision = -1;  // the TAS's base revision it searched from
    QString targetId;
    QString target;         // the target in words ("Speed")
    QString settings;       // what searched, in words ("Brute force · 2 passes · CPU")
    QStringList passes;
    QString resultLabel;    // the first result column ("Speed")
    QString resultKind;     // its kind (ResultFormat.js)
    QString better;         // "lower", "higher" or ""
    double result = kNone;
    QString resultText;     // as shown, when there is no value (others' rows)
    double change = kNone;  // result - the base's result, in the column's unit
    QString changeText;     // as shown, when there is no value
    double gain = kNone;    // the change, > 0 when better
    double attempts = kNone;
    QString attemptsText;
    QString attemptsExactText;
    qint64 elapsedMs = -1;
    double raceAtMs = kNone;  // the race time of its best (its "At" column)
    qint64 changesFromMs = -1;  // where its search's passes start changing the run
    qint64 at = 0;          // when it was saved (ms since the epoch)
    QString source;         // where it came from, as its owner shows it
    QString inputFile;
    QString packsDirectory;
    QString replayPath;
    QVariantMap record;     // the saved restart (SearchSessionStore row)
};

// One search of a map as History lists it (docs/TABS.md, "History"): what
// searched, and what its restarts came to.
struct HistorySearch {
    QString key;            // unique in the list: its session folder, or for someone else's "source<n>:..."
    QString owner;          // "" for this ForeverTAS
    QString ownerId;
    bool local = true;
    QString session;        // its session folder ("" for others')
    QVariantMap facts;      // the session (SearchSessionStore::Session)
    QString tasId;
    QString tasName;
    QString tabId;
    QString tabName;
    int searchNumber = 0;   // others' as they number it (ours: HistoryModel counts them)
    QString targetId;
    QString target;
    QString settings;
    QStringList passes;
    qint64 created = 0;     // when it started (ms since the epoch)
    qint64 last = 0;        // when its newest restart was saved
    bool running = false;
    int restarts = 0;       // saved, and the one running
    qint64 lastRestart = -1;  // the highest restart number saved
    int gains = 0;          // restarts better than the base they searched from
    QString resultLabel;    // the first result column
    QString resultKind;
    QString better;
    double best = HistoryRow::kNone;  // the best of its restarts' results
    QString bestText;       // as shown, when there is no value (others')
    qint64 bestRestart = -1;
    QString bestKey;        // its best restart's row key
    bool bestRunning = false;  // the best is the running restart's
};

// Rows found by key: a list that changes keeps the views' place and moves
// only what changed (a reset would put them back at the top, and repaint
// every row, at every live update of a search).
class KeyedListModel : public QAbstractListModel {
    Q_OBJECT
public:
    using QAbstractListModel::QAbstractListModel;

protected:
    // Makes `shown` (keys: theirs, in order) the rows shown in `rows`
    // (`rowKeys`): what went, what came, the new order, and the rows that are
    // other objects than before.
    template<typename Row>
    void show(std::vector<Row> &rows, QStringList &rowKeys, std::vector<Row> shown, const QStringList &keys);
};

// A map's searches (History's first page): HistoryModel fills and filters it.
class HistorySearchesModel final : public KeyedListModel {
    Q_OBJECT
    // "when" (newest first), "search", "best" (best first), "restarts",
    // "gains", "target", "tas", "owner".
    Q_PROPERTY(QString sortKey READ sortKey WRITE setSortKey NOTIFY sortChanged)
    Q_PROPERTY(bool sortAscending READ sortAscending WRITE setSortAscending NOTIFY sortChanged)
    Q_PROPERTY(int count READ count NOTIFY searchesChanged)
    // The first result column every search shown has ({label, kind}), {} when they differ.
    Q_PROPERTY(QVariantMap sharedResult READ sharedResult NOTIFY searchesChanged)

public:
    using SearchPtr = std::shared_ptr<const HistorySearch>;
    enum Role {
        KeyRole = Qt::UserRole + 1, OwnerRole, LocalRole, SessionRole, TasIdRole, TasNameRole, TasKnownRole,
        TasColorRole, TabIdRole, TabNameRole, TabOpenRole, SearchNumberRole, TargetIdRole, TargetRole,
        SettingsRole, PassesRole, CreatedRole, LastRole, RunningRole, RestartsRole, GainsRole, ResultLabelRole,
        ResultKindRole, BetterRole, BestRole, BestTextRole, BestRestartRole, BestCellRole, BestCellUnitRole,
        TasBestRole
    };

    explicit HistorySearchesModel(HistoryModel *history);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString sortKey() const { return sortKey_; }
    void setSortKey(const QString &value);
    bool sortAscending() const { return sortAscending_; }
    void setSortAscending(bool value);
    Q_INVOKABLE void setSortOrder(const QString &key, bool ascending);
    int count() const { return static_cast<int>(rows_.size()); }
    QVariantMap sharedResult() const { return sharedResult_; }

    // A search's roles by name, {} when out of range.
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE int indexOfKey(const QString &key) const;
    // A search's roles by name.
    QVariantMap mapOf(const HistorySearch &search) const;

    // HistoryModel: the searches to show (filtered), sorted here.
    void showSearches(std::vector<SearchPtr> searches);

signals:
    void sortChanged();
    void searchesChanged();

private:
    bool less(const HistorySearch &a, const HistorySearch &b) const;
    QVariant value(const HistorySearch &search, int role) const;
    void resort();

    HistoryModel *history_;
    QString sortKey_ = QStringLiteral("when");
    bool sortAscending_ = false;
    std::vector<SearchPtr> unsorted_;
    std::vector<SearchPtr> rows_;
    QStringList keys_;
    QVariantMap sharedResult_;
};

// A map's History (docs/TABS.md): its searches (`searches`), whatever their
// TAS and tab, saved or running, and other sources' (TAS together: other
// people's); and the restarts of the search opened (`search`), the rows of
// this model, which the History panel filters and sorts. TabManager keeps
// one, on the shown tab's map.
//
// Nothing is read until a panel shows it (historyShown, tasesShown), and
// then off the window's thread: the searches from their sessions and a
// summary each (summary.json, which History keeps), the restarts of the
// search opened when it is opened.
//
// Rows of another source: addSource() takes any list model whose role
// names are this model's (see roleNames(); a source names its own roles
// for ours with `roles`, {ourRole: theirRole}). Its rows are read again
// whenever it changes; a row with no owner is taken as someone else's
// ("Someone"). Every role is optional except a result: rows with no `tasId`
// are grouped under their `tasName`, and into searches by their
// `searchNumber`.
class HistoryModel final : public KeyedListModel {
    Q_OBJECT
    Q_PROPERTY(QString mapKey READ mapKey NOTIFY mapKeyChanged)
    // The panels that show History: it is read while one of them is shown.
    Q_PROPERTY(bool historyShown READ historyShown WRITE setHistoryShown NOTIFY shownChanged)
    Q_PROPERTY(bool tasesShown READ tasesShown WRITE setTasesShown NOTIFY shownChanged)
    // The map's searches are being read.
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(forevertas::app::HistorySearchesModel *searches READ searches CONSTANT)
    // The TAS the searches are filtered on ("" every TAS).
    Q_PROPERTY(QString tasFilter READ tasFilter WRITE setTasFilter NOTIFY filterChanged)
    // The search opened (a key of `searches`), "" none: the rows are its restarts.
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY searchChanged)
    // The search opened, as `searches` gives it ({} none).
    Q_PROPERTY(QVariantMap openedSearch READ openedSearch NOTIFY rowsChanged)
    // Words the rows must have (owner, result column, passes), any case.
    Q_PROPERTY(QString textFilter READ textFilter WRITE setTextFilter NOTIFY filterChanged)
    // Only rows better than the base they searched from.
    Q_PROPERTY(bool improvedOnly READ improvedOnly WRITE setImprovedOnly NOTIFY filterChanged)
    // "result" (best first), "gain", "when", "restart", "base", "attempts",
    // "elapsed", "raceAt", "owner".
    Q_PROPERTY(QString sortKey READ sortKey WRITE setSortKey NOTIFY sortChanged)
    Q_PROPERTY(bool sortAscending READ sortAscending WRITE setSortAscending NOTIFY sortChanged)
    // Every restart of the search (else the newest 256).
    Q_PROPERTY(bool allRestarts READ allRestarts WRITE setAllRestarts NOTIFY allRestartsChanged)
    // The search has older restarts than those read.
    Q_PROPERTY(bool truncated READ truncated NOTIFY rowsChanged)
    // Its restarts are being read.
    Q_PROPERTY(bool readingRows READ readingRows NOTIFY rowsChanged)
    Q_PROPERTY(int count READ count NOTIFY rowsChanged)
    // The search's restarts before filtering.
    Q_PROPERTY(int totalCount READ totalCount NOTIFY rowsChanged)
    // The map's searches, and those of the TAS filtered on (all when none is).
    Q_PROPERTY(int searchCount READ searchCount NOTIFY rowsChanged)
    Q_PROPERTY(int tasSearchCount READ tasSearchCount NOTIFY rowsChanged)
    // Searches of someone else's (TAS together) among the map's.
    Q_PROPERTY(int othersCount READ othersCount NOTIFY rowsChanged)
    // Searches of more than one owner (the owner is shown only then).
    Q_PROPERTY(bool ownerShown READ ownerShown NOTIFY rowsChanged)
    // Searches of more than one TAS shown (their TAS is shown then).
    Q_PROPERTY(bool severalTases READ severalTases NOTIFY rowsChanged)
    // The first result column every row shown has ({label, kind}), {} when
    // they differ.
    Q_PROPERTY(QVariantMap sharedResult READ sharedResult NOTIFY rowsChanged)

public:
    enum Role {
        KeyRole = Qt::UserRole + 1, OwnerRole, OwnerIdRole, RowIdRole, LocalRole, TasIdRole, TasNameRole, TasKnownRole,
        TasColorRole, TasRevisionRole, TabIdRole, TabNameRole, TabOpenRole, SessionRole,
        SearchNumberRole, RestartRole, RunningRole, AbortedRole, BaseRevisionRole, TargetIdRole,
        TargetRole, SettingsRole, PassesRole, ResultLabelRole, ResultKindRole, BetterRole,
        ResultRole, ResultTextRole, ChangeRole, ChangeTextRole, GainRole, AttemptsRole,
        AttemptsTextRole, AttemptsExactTextRole, ElapsedRole, AtRole, RaceAtRole, ChangesFromRole, SourceRole, KeptRole,
        BestRole, RecordRole,
        // the History panel's figures, formatted (as HistoryFormat does): for each row, formatted from a row the
        // view would pass whole (every role, records included) cost a second over many rows
        ResultCellRole, ResultCellUnitRole, ChangeCellRole, DirectionRole
    };

    // tabs: the open tabs (their running restarts, names) and the TASes
    // (names, lineage); null for rows of the sources only (tests).
    explicit HistoryModel(TabManager *tabs, TasLibrary *library, QObject *parent = nullptr);
    ~HistoryModel() override;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString mapKey() const { return mapKey_; }
    // The map whose History it is (TabManager: the shown tab's).
    void setMapKey(const QString &mapKey);
    bool historyShown() const { return historyShown_; }
    void setHistoryShown(bool value);
    bool tasesShown() const { return tasesShown_; }
    void setTasesShown(bool value);
    bool loading() const { return loading_; }
    HistorySearchesModel *searches() { return &searches_; }
    QString tasFilter() const { return tasFilter_; }
    void setTasFilter(const QString &value);
    QString search() const { return search_; }
    void setSearch(const QString &key);
    QVariantMap openedSearch() const;
    QString textFilter() const { return textFilter_; }
    void setTextFilter(const QString &value);
    bool improvedOnly() const { return improvedOnly_; }
    void setImprovedOnly(bool value);
    QString sortKey() const { return sortKey_; }
    void setSortKey(const QString &value);
    bool sortAscending() const { return sortAscending_; }
    void setSortAscending(bool value);
    Q_INVOKABLE void setSortOrder(const QString &key, bool ascending);
    bool allRestarts() const { return allRestarts_; }
    void setAllRestarts(bool value);
    bool truncated() const { return truncated_; }
    bool readingRows() const { return readingRows_; }
    int count() const { return static_cast<int>(visible_.size()); }
    int totalCount() const { return allCount_; }
    int searchCount() const { return searchCount_; }
    int tasSearchCount() const { return tasSearchCount_; }
    int othersCount() const { return othersCount_; }
    bool ownerShown() const { return ownerShown_; }
    bool severalTases() const { return severalTases_; }
    QVariantMap sharedResult() const { return sharedResult_; }

    // A row's roles by name, {} when out of range.
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE int indexOfKey(const QString &key) const;
    // The visible row of a session's restart (-1 when not shown).
    Q_INVOKABLE int indexOf(const QString &session, qint64 restart) const;
    // A row's inputs ("" when they cannot be read: someone else's row); a
    // running restart's are its search's current best.
    Q_INVOKABLE QString inputsOf(int row) const;
    // The tab whose search runs a running restart's row (-1 for any other row).
    Q_INVOKABLE int runningTab(int row) const;
    // The setup a row's search started with, with that restart's pass seeds
    // (SearchSessionStore::Setup) and a name for it ("Main, search 3,
    // restart 2"); {} when it was not saved (older searches, others' rows).
    Q_INVOKABLE QVariantMap setupOf(int row) const;
    // The base inputs a row's restart searched from: the session's copy, else
    // (older searches) its TAS's revision. "" when neither is there.
    Q_INVOKABLE QString baseOf(int row) const;
    // A TAS's best: of its searches for the target it searched last, {key,
    // result, resultKind, resultLabel, target, restart, session,
    // searchNumber, running}; {} when it has none (or History is not read).
    Q_INVOKABLE QVariantMap bestOfTas(const QString &tasId) const;
    // How many restarts a TAS has (every search's).
    Q_INVOKABLE int rowsOfTas(const QString &tasId) const;
    // A session as History lists it: {searchNumber, tasName, tabName, target}.
    Q_INVOKABLE QVariantMap searchOf(const QString &session) const;
    // Reads the map's History again (when shown; else when it next is).
    Q_INVOKABLE void reload();
    // A one-shot, explicit read: listing by command must not keep an
    // invisible panel alive or mistake its still-unread model for zero rows.
    bool prepareLocalListing();
    // Opens a search's session folder in the file manager.
    Q_INVOKABLE void openFolder(const QString &searchKey) const;
    // Whether the map's 0.3 key was known when its searches were read (it
    // is once a viewer has loaded the map): until then, History saved by 0.3
    // is not among them (reload() once it is).
    bool legacyKeyKnown() const { return legacyKeyKnown_; }

    // Rows of another source (TAS together): a list model with this model's
    // role names, or its own names for them (roles: {ourRole: theirRole}).
    // Not owned; a source deleted goes with its rows. With a mapKey, its rows
    // show only on that map.
    void addSource(QAbstractItemModel *source, const QVariantMap &roles = {}, const QString &mapKey = {});
    void removeSource(QAbstractItemModel *source);

    // The saved rows of a session (tests, tools), as the model reads them.
    static std::vector<HistoryRow> ReadSession(const QVariantMap &session, bool allRestarts,
                                               bool *truncated = nullptr);
    // A session as History lists it, its summary brought up to date (and
    // saved when it changed); nothing when it saved no restart. Reads
    // files only: any thread.
    static std::optional<HistorySearch> ReadSearch(const QString &directory);
    // A map's searches, oldest first (ReadSearch of each of its sessions).
    static std::vector<HistorySearch> ReadSearches(const QString &mapKey);

    // the searches' figures HistorySearchesModel shows
    int searchNumber(const HistorySearch &search) const;
    int tasColor(const QString &tasId) const;
    QString tasName(const HistorySearch &search) const;
    bool tasKnown(const HistorySearch &search) const;
    QString tabName(const HistorySearch &search) const;
    bool tabOpen(const HistorySearch &search) const;
    bool tasBest(const HistorySearch &search) const;

signals:
    void mapKeyChanged();
    void shownChanged();
    void loadingChanged();
    void filterChanged();
    void searchChanged();
    void sortChanged();
    void allRestartsChanged();
    void rowsChanged();

private:
    // A row is never changed once made: a list that changes replaces its
    // rows, and the rows shown stay as they were until the next refresh.
    using RowPtr = std::shared_ptr<const HistoryRow>;
    using SearchPtr = HistorySearchesModel::SearchPtr;

    struct Source {
        QPointer<QAbstractItemModel> model;
        QVariantMap roles;
        QString mapKey;
        std::vector<RowPtr> rows;
        std::vector<QMetaObject::Connection> connections;
    };

    bool wanted() const;
    void listSearches();
    void finishListing(int listing);
    void readRows();
    bool keepSavedRow(std::vector<RowPtr> &page, RowPtr row) const;
    void addSession(const QString &directory);
    void addSavedRow(const QString &directory, qint64 restart);
    void readSource(Source &source);
    void refreshLive();
    void watchTabs();
    void derive();
    void scheduleRefresh();
    void refresh();
    bool accepts(const HistoryRow &row) const;
    bool less(const HistoryRow &a, const HistoryRow &b) const;
    QVariant value(const HistoryRow &row, int role) const;
    const HistoryRow *visibleRow(int row) const;
    std::vector<RowPtr> allRows() const;
    // every search: ours (with the running restarts) and the sources'
    std::vector<SearchPtr> allSearches() const;
    const HistorySearch *findSearch(const QString &key) const;

    QPointer<TabManager> tabs_;
    TasLibrary *library_ = nullptr;
    HistorySearchesModel searches_{this};
    QString mapKey_;
    bool historyShown_ = false;
    bool tasesShown_ = false;
    bool loading_ = false;
    bool legacyKeyKnown_ = false;
    QString listedKey_;     // the map whose searches were read ("" none)
    QSet<QString> changedWhileListing_;
    int listing_ = 0;       // the latest reading's number (older ones are dropped)
    int rowsReading_ = 0;
    bool readingRows_ = false;
    QString tasFilter_;
    QString search_;
    QString textFilter_;
    bool improvedOnly_ = false;
    QString sortKey_ = QStringLiteral("when");
    bool sortAscending_ = false;
    bool allRestarts_ = false;
    bool truncated_ = false;

    // the map's searches as read (ours), then updated as restarts are saved
    std::vector<SearchPtr> saved_;
    // the search opened: its saved rows, then the running one; each source's rows are its own
    std::vector<RowPtr> rows_;
    std::vector<RowPtr> live_;
    std::vector<RowPtr> savedWhileReading_;
    bool pageOverflowWhileReading_ = false;
    std::vector<Source> sources_;
    // the running restarts on this map (their search's session -> row)
    QHash<QString, RowPtr> running_;
    // each TAS's kept restarts, as last read (by its edits so far): a TAS
    // no tab shows has its lineage read from its file at each question
    struct KeptOfTas {
        quint64 serial = 0;
        QList<QPair<QString, QVariantMap>> rows;   // a restart's row key, and what became of it
    };
    QHash<QString, KeptOfTas> keptOfTas_;
    // derived
    QHash<QString, QVariantList> kept_;
    QHash<QString, int> searchNumbers_;   // session -> its number
    QSet<QString> best_;                   // the TASes' best searches' keys
    QSet<QString> bestRows_;               // their best rows' keys
    QHash<QString, int> tasColors_;
    std::vector<SearchPtr> searchList_;    // allSearches() at the last refresh
    // the rows shown: what the views read until the next refresh, whatever
    // the lists above did meanwhile (they share the rows)
    std::vector<RowPtr> visible_;
    QStringList visibleKeys_;
    bool ownerShown_ = false;
    int allCount_ = 0;
    int searchCount_ = 0;
    int tasSearchCount_ = 0;
    int othersCount_ = 0;
    bool severalTases_ = false;
    QVariantMap sharedResult_;
    QTimer refreshTimer_;
    QTimer liveTimer_;
    QTimer listTimer_;
    std::vector<QMetaObject::Connection> tabConnections_;
};

}  // namespace forevertas::app

#endif
