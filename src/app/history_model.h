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
#include <vector>

namespace forevertas::app {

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

// A map's History (docs/TABS.md): every restart of every search on it,
// whatever its TAS and tab, the restarts running in the tabs now, and the
// rows of other sources (TAS together: other people's rows), as one list
// the History panel filters and sorts. TabManager keeps one, on the shown
// tab's map.
//
// Rows of another source: addSource() takes any list model whose role
// names are this model's (see roleNames(); a source names its own roles
// for ours with `roles`, {ourRole: theirRole}). Its rows are read again
// whenever it changes; a row with no owner is taken as someone else's
// ("Someone"). Every role is optional except a result: rows with no `tasId`
// are grouped under their `tasName`.
class HistoryModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString mapKey READ mapKey NOTIFY mapKeyChanged)
    // The TAS the rows are filtered on ("" every TAS).
    Q_PROPERTY(QString tasFilter READ tasFilter WRITE setTasFilter NOTIFY filterChanged)
    // One search's rows only (its session folder, "" every search).
    Q_PROPERTY(QString sessionFilter READ sessionFilter WRITE setSessionFilter NOTIFY filterChanged)
    // Words the rows must have (TAS, tab, target, settings, owner), any case.
    Q_PROPERTY(QString textFilter READ textFilter WRITE setTextFilter NOTIFY filterChanged)
    // Only rows better than the base they searched from.
    Q_PROPERTY(bool improvedOnly READ improvedOnly WRITE setImprovedOnly NOTIFY filterChanged)
    // "result" (best first), "gain", "when", "tas", "tab", "search",
    // "restart", "base", "target", "attempts", "elapsed", "owner".
    Q_PROPERTY(QString sortKey READ sortKey WRITE setSortKey NOTIFY sortChanged)
    Q_PROPERTY(bool sortAscending READ sortAscending WRITE setSortAscending NOTIFY sortChanged)
    // Every restart of every search (else the newest 256 of each).
    Q_PROPERTY(bool allRestarts READ allRestarts WRITE setAllRestarts NOTIFY allRestartsChanged)
    // Some searches have older restarts than those read.
    Q_PROPERTY(bool truncated READ truncated NOTIFY rowsChanged)
    Q_PROPERTY(int count READ count NOTIFY rowsChanged)
    // The rows before filtering (other sources' too), and of those someone else's (TAS together).
    Q_PROPERTY(int totalCount READ totalCount NOTIFY rowsChanged)
    Q_PROPERTY(int othersCount READ othersCount NOTIFY rowsChanged)
    // The rows of the TAS filtered on (all of them when none is).
    Q_PROPERTY(int tasCount READ tasCount NOTIFY rowsChanged)
    // Rows of more than one owner (the owner is shown only then).
    Q_PROPERTY(bool ownerShown READ ownerShown NOTIFY rowsChanged)
    // Rows of more than one TAS after filtering (their TAS is shown then).
    Q_PROPERTY(bool severalTases READ severalTases NOTIFY rowsChanged)
    // The first result column every row shown has ({label, kind}), {} when
    // they differ (several targets).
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
    QString tasFilter() const { return tasFilter_; }
    void setTasFilter(const QString &value);
    QString sessionFilter() const { return sessionFilter_; }
    void setSessionFilter(const QString &value);
    QString textFilter() const { return textFilter_; }
    void setTextFilter(const QString &value);
    bool improvedOnly() const { return improvedOnly_; }
    void setImprovedOnly(bool value);
    QString sortKey() const { return sortKey_; }
    void setSortKey(const QString &value);
    bool sortAscending() const { return sortAscending_; }
    void setSortAscending(bool value);
    bool allRestarts() const { return allRestarts_; }
    void setAllRestarts(bool value);
    bool truncated() const { return truncated_; }
    int count() const { return static_cast<int>(visible_.size()); }
    int totalCount() const { return allCount_; }
    int othersCount() const { return othersCount_; }
    int tasCount() const { return tasCount_; }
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
    // A TAS's best: of its rows for the target it searched last, {key,
    // result, resultKind, resultLabel, target, restart, searchNumber,
    // running}; {} when it has none.
    Q_INVOKABLE QVariantMap bestOfTas(const QString &tasId) const;
    // How many rows a TAS has (every row, not only those shown).
    Q_INVOKABLE int rowsOfTas(const QString &tasId) const;
    // A session as its rows show it: {searchNumber, tasName, tabName, target}.
    Q_INVOKABLE QVariantMap searchOf(const QString &session) const;
    // Reads the map's saved History again.
    Q_INVOKABLE void reload();
    // Whether the map's 0.3 key was known when its saved History was read
    // (it is once a viewer has loaded the map): until then, History saved by
    // 0.3 is not among the rows (reload() once it is).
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

signals:
    void mapKeyChanged();
    void filterChanged();
    void sortChanged();
    void allRestartsChanged();
    void rowsChanged();

private:
    // A row is never changed once made: a list that changes replaces its
    // rows, and the rows shown stay as they were until the next refresh.
    using RowPtr = std::shared_ptr<const HistoryRow>;

    bool legacyKeyKnown_ = false;
    struct Source {
        QPointer<QAbstractItemModel> model;
        QVariantMap roles;
        QString mapKey;
        std::vector<RowPtr> rows;
        std::vector<QMetaObject::Connection> connections;
    };

    void loadSaved();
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

    QPointer<TabManager> tabs_;
    TasLibrary *library_ = nullptr;
    QString mapKey_;
    QString tasFilter_;
    QString sessionFilter_;
    QString textFilter_;
    bool improvedOnly_ = false;
    QString sortKey_ = QStringLiteral("result");
    bool sortAscending_ = false;
    bool allRestarts_ = false;
    bool truncated_ = false;

    // saved rows, then running ones; each source's rows are its own
    std::vector<RowPtr> rows_;
    std::vector<RowPtr> live_;
    std::vector<Source> sources_;
    QVariantList sessions_;
    // derived: by row key
    QHash<QString, QVariantList> kept_;
    QHash<QString, int> searchNumbers_;   // session -> its number
    QSet<QString> best_;
    QHash<QString, int> tasColors_;
    // the rows shown: what the views read until the next refresh, whatever
    // the lists above did meanwhile (they share the rows)
    std::vector<RowPtr> visible_;
    QStringList visibleKeys_;
    int tasCount_ = 0;
    bool ownerShown_ = false;
    int allCount_ = 0;
    int othersCount_ = 0;
    bool severalTases_ = false;
    QVariantMap sharedResult_;
    QTimer refreshTimer_;
    QTimer liveTimer_;
    std::vector<QMetaObject::Connection> tabConnections_;
};

}  // namespace forevertas::app

#endif
